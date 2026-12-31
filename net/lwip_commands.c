/* Bounded commands for the native scheduler's lwIP worker. GPL v2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "kowner.h"
#include "ksched.h"
#include "ksched_sequence.h"
#include "lwip_commands.h"
#include "lwip/init.h"

#define COMMAND_CAPACITY 8
#define COMMAND_BATCH_LIMIT 2

typedef struct {
    LWIP_COMMAND_ID id;
    LWIP_COMMAND_RUN run;
    LWIP_COMMAND_ARGS args;
    LONG result;
    enum { COMMAND_FREE, COMMAND_PENDING, COMMAND_RUNNING, COMMAND_DONE } state;
} LWIP_COMMAND;

static LWIP_COMMAND commands[COMMAND_CAPACITY];
static LWIP_COMMAND_ID next_id;
static KSCHED_WAIT_SEQUENCE changes;
static BOOL accepting;

static LWIP_COMMAND *find_command(LWIP_COMMAND_ID id)
{
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(commands); i++)
        if (commands[i].state != COMMAND_FREE && commands[i].id == id)
            return &commands[i];
    return NULL;
}

static LWIP_COMMAND *oldest_pending(void)
{
    LWIP_COMMAND *oldest = NULL;
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(commands); i++)
        if (commands[i].state == COMMAND_PENDING && (!oldest || commands[i].id < oldest->id))
            oldest = &commands[i];
    return oldest;
}

static LONG submit(LWIP_COMMAND_RUN run, const LWIP_COMMAND_ARGS *args, void *staging,
                   LWIP_COMMAND_ID *id)
{
    uintptr_t flags;
    LONG error;
    unsigned i;

    if (!ksched_spawn_allowed())
        return EACCDN;
    if (!run || !args || !id || *id)
        return EINVAL;
    flags = kowner_irq_save();
    if (!accepting) {
        error = EACCDN;
    } else if (next_id == UINT64_MAX) {
        error = EOVERFLOW;
    } else {
        error = EAGAIN;
        for (i = 0; i < ARRAY_SIZE(commands); i++) {
            LWIP_COMMAND *command = &commands[i];

            if (command->state != COMMAND_FREE)
                continue;
            command->id = ++next_id;
            command->run = run;
            command->args = *args;
            command->args.context = staging;
            command->state = COMMAND_PENDING;
            *id = command->id;
            ksched_wake_sequence(&changes);
            error = E_OK;
            break;
        }
    }
    kowner_irq_restore(flags);
    return error;
}

LONG lwip_command_submit(LWIP_COMMAND_RUN run, const LWIP_COMMAND_ARGS *args, LWIP_COMMAND_ID *id)
{
    return submit(run, args, NULL, id);
}

static LONG collect(LWIP_COMMAND_ID *id, LONG *result)
{
    LWIP_COMMAND *command;
    uintptr_t flags;
    LONG error;

    /* A task may still release its submitted command during shutdown. */
    if (!ksched_context_id())
        return EACCDN;
    if (!id)
        return EINVAL;
    flags = kowner_irq_save();
    command = find_command(*id);
    if (!command) {
        error = EIHNDL;
    } else if (command->state == COMMAND_RUNNING || (result && command->state != COMMAND_DONE)) {
        error = EAGAIN;
    } else {
        if (result)
            *result = command->result;
        *command = (LWIP_COMMAND){0};
        *id = 0;
        ksched_wake_sequence(&changes);
        error = E_OK;
    }
    kowner_irq_restore(flags);
    return error;
}

LONG lwip_command_take(LWIP_COMMAND_ID *id, LONG *result)
{
    return result ? collect(id, result) : EINVAL;
}

LONG lwip_command_discard(LWIP_COMMAND_ID *id)
{
    return collect(id, NULL);
}

static BOOL command_ready(void *argument)
{
    const LWIP_COMMAND_ID *id = argument;
    const LWIP_COMMAND *command = find_command(*id);

    return !command || command->state == COMMAND_DONE;
}

LONG lwip_command_wait(LWIP_COMMAND_ID *id, LONG *result)
{
    KSCHED_WAIT_OBSERVATION observation;

    for (;;) {
        KSCHED_WAIT_RESULT status;
        LONG error;

        ksched_sequence_observe(&changes, &observation);
        error = lwip_command_take(id, result);
        if (error != EAGAIN)
            return error;
        status = ksched_wait_signal_observed(command_ready, id, &observation);
        if (status != KSCHED_WAIT_READY) {
            lwip_command_discard(id);
            return status == KSCHED_WAIT_SIGNAL ? EINTR : EACCDN;
        }
    }
}

LONG lwip_command_call(LWIP_COMMAND_RUN run, void *staging)
{
    LWIP_COMMAND_ARGS args = {0};
    LWIP_COMMAND_ID id = 0;
    LONG result, error = submit(run, &args, staging, &id);

    if (error != E_OK)
        return error;
    /* A submitted callback runs on the root before it reclaims this
     * continuation. Keep the staging alive through the short handoff. */
    while ((error = lwip_command_take(&id, &result)) == EAGAIN) {
        if (!ksched_wait_ready(command_ready, &id)) {
            lwip_command_discard(&id);
            return EACCDN;
        }
    }
    return error == E_OK ? result : error;
}

BOOL lwip_commands_empty(void)
{
    unsigned i;

    ptos_lwip_assert_core();
    for (i = 0; i < ARRAY_SIZE(commands); i++)
        if (commands[i].state != COMMAND_FREE)
            return FALSE;
    return TRUE;
}

void lwip_commands_open(void)
{
    ptos_lwip_assert_core();
    LWIP_ASSERT("close and collect previous lwIP commands before opening",
                !accepting && lwip_commands_empty());
    accepting = TRUE;
}

BOOL lwip_commands_run(void)
{
    unsigned work = COMMAND_BATCH_LIMIT;
    LWIP_COMMAND *command;

    ptos_lwip_assert_core();
    while (work-- && (command = oldest_pending())) {
        command->state = COMMAND_RUNNING;
        command->result = command->run(&command->args);
        command->args.context = NULL;
        command->state = COMMAND_DONE;
        ksched_wake_sequence(&changes);
    }
    return oldest_pending() != NULL;
}

void lwip_commands_close(void)
{
    unsigned i;

    ptos_lwip_assert_core();
    if (!accepting)
        return;
    accepting = FALSE;
    for (i = 0; i < ARRAY_SIZE(commands); i++) {
        if (commands[i].state == COMMAND_PENDING) {
            commands[i].result = EACCDN;
            commands[i].args.context = NULL;
            commands[i].state = COMMAND_DONE;
        }
    }
    ksched_wake_sequence(&changes);
}
