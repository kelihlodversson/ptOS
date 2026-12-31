/* Private kernel command transport for the lwIP worker. */
#ifndef PTOS_LWIP_COMMANDS_H
#define PTOS_LWIP_COMMANDS_H

#include "portab.h"

typedef UQUAD LWIP_COMMAND_ID;

typedef struct {
    ULONG words[4];
    void *context; /* Kernel staging borrowed by lwip_command_call(). */
} LWIP_COMMAND_ARGS;

/* Worker callbacks must be bounded and must not wait or access user memory. */
typedef LONG (*LWIP_COMMAND_RUN)(const LWIP_COMMAND_ARGS *args);

/* Only native kernel task context may submit or collect. Kernel-owned
 * arguments are copied by value and may contain scalars or kernel IDs.
 * Tickets have one owner. Take, discard and an interrupted wait consume
 * the ticket. An interrupted wait preserves the effects of completed work. */
LONG lwip_command_submit(LWIP_COMMAND_RUN run, const LWIP_COMMAND_ARGS *args, LWIP_COMMAND_ID *id);
LONG lwip_command_take(LWIP_COMMAND_ID *id, LONG *result);
LONG lwip_command_wait(LWIP_COMMAND_ID *id, LONG *result);
/* Discard prevents pending execution and releases a completed result. It
 * does not roll back an operation which already ran. */
LONG lwip_command_discard(LWIP_COMMAND_ID *id);
/* Bounded synchronous handoff. The callback may use staging until it
 * returns. It must not retain the pointer or access user memory. */
LONG lwip_command_call(LWIP_COMMAND_RUN run, void *staging);

/* Worker context only. Closing completes pending commands with EACCDN.
 * The owner can still collect any completion after admission closes. */
void lwip_commands_open(void);
BOOL lwip_commands_run(void);
void lwip_commands_close(void);
BOOL lwip_commands_empty(void);

#endif
