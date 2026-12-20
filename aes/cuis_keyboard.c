/* Focus-scoped keyboard snapshots. SPDX-License-Identifier: GPL-2.0-or-later */
#include "emutos.h"
#include "cuis.h"
#include "cuis_input.h"
#include "cuis_keyboard.h"
#include "kbd.h"
#include "../fs/xep.h"
#include "biosext.h"
#include "gemerror.h"
#include "string.h"
#include "../bdos/kproc.h"
#include "../bios/ikbd.h"

#define KBD_QUEUE_CAPACITY 32
#define KBD_READER_LIMIT 64
#define KBD_CHORD_LIMIT 8

extern PD *run;

typedef struct {
    KBD_STATE state;
    BOOL caps;
} KEYBOARD_RECORD;

typedef struct {
    struct cuis_client *client;
    BOOL delivered_caps;
    KBD_STATE chords[KBD_CHORD_LIMIT];
} KEYBOARD_READER;

static XEP_PROVIDER *keyboard_provider;
static XEP_CLIENT *shortcut_owner;
static struct cuis_client *focus;
static BOOL console_lease;
static ULONG global_policy = CONF_CUIS_GLOBAL_SHORTCUTS ? KBD_ALLOW_CTRL | KBD_ALLOW_META : 0;
static KBD_STATE physical, excluded, ordinary, suppression, shortcut;

static const KBD_STATE ordinary_cancel = {{KBD_CANCEL}};
static const KBD_STATE global_cancel = {{KBD_GLOBAL | KBD_CANCEL}};
static const KBD_STATE global_release = {{KBD_GLOBAL}};

static BOOL assigned_key(unsigned key)
{
    return (key >= 1 && key <= 0x53 && key != 0x37 &&
            (key <= 0x44 || (key >= 0x47 && key <= 0x50 && key != 0x49 && key != 0x4c) ||
             key >= 0x52)) ||
        key == 0x56 || (key >= 0x60 && key <= 0x72) ||
        (key >= KBD_RIGHT_CONTROL && key <= KBD_LAST_ASSIGNED);
}

static void publish(XEP_CLIENT *subscription, const KBD_STATE *state)
{
    const KEYBOARD_RECORD record = {*state, keyboard_caps_state()};

    (void)xep_deliver(subscription, &record);
}

static void publish_focused(const KBD_STATE *state)
{
    XEP_CLIENT *subscription;

    if (!focus) return;
    for (subscription = xep_first(keyboard_provider); subscription; subscription = xep_next(subscription)) {
        const KEYBOARD_READER *reader = xep_context(subscription);

        if (reader->client == focus) publish(subscription, state);
    }
}

static void finish_shortcut(const KBD_STATE *record)
{
    if (!shortcut_owner) return;
    publish(shortcut_owner, record);
    shortcut_owner = NULL;
}

void cuis_keyboard_focus(struct cuis_client *client, BOOL console)
{
    if (console && !console_lease) finish_shortcut(&global_cancel);
    console_lease = console;
    if (focus == client) return;
    publish_focused(&ordinary_cancel);
    focus = client;
    excluded = physical;
    ordinary = (KBD_STATE){0};
    keyboard_stop_console_repeat();
    publish_focused(&ordinary);
}

static BOOL keyboard_routed(void)
{
    return focus != NULL || shortcut_owner != NULL || kbd_has_keys(&suppression);
}

static void update_ordinary(void)
{
    KBD_STATE next = {0};
    unsigned i;

    if (!focus) return;
    if (!kbd_has_keys(&suppression))
        for (i = 1; i < sizeof(next.bytes); i++)
            next.bytes[i] = physical.bytes[i] & ~excluded.bytes[i];
    if (memcmp(&next, &ordinary, sizeof(next))) {
        ordinary = next;
        publish_focused(&ordinary);
    }
}

static XEP_CLIENT *matching_reader(void)
{
    XEP_CLIENT *subscription;
    unsigned i;

    if (!global_policy || console_lease) return NULL;
    for (subscription = xep_first(keyboard_provider); subscription; subscription = xep_next(subscription)) {
        const KEYBOARD_READER *reader = xep_context(subscription);

        if (!reader->client) continue;
        for (i = 0; i < KBD_CHORD_LIMIT; i++)
            if (!memcmp(&physical, &reader->chords[i], sizeof(physical))) return subscription;
    }
    return NULL;
}

int cuis_keyboard_physical(unsigned key, BOOL down)
{
    UQUAD flags = cuis_input_lock();
    int consumed = !console_lease && keyboard_routed();

    if (assigned_key(key)) {
        if (!!kbd_down(&physical, key) == !!down) consumed = -1;
        else {
            kbd_set(&physical, key, down);
            if (key == 0x3a) keyboard_caps_transition(down);
            if (down) {
                finish_shortcut(&global_cancel);
                shortcut_owner = matching_reader();
                suppression = (KBD_STATE){0};
                consumed = focus != NULL;
                if (shortcut_owner) {
                    if (kbd_has_keys(&ordinary)) {
                        publish_focused(&ordinary_cancel);
                        ordinary = (KBD_STATE){0};
                    }
                    suppression = shortcut = physical;
                    shortcut.bytes[0] = KBD_GLOBAL;
                    publish(shortcut_owner, &shortcut);
                    keyboard_stop_console_repeat();
                    consumed = TRUE;
                }
            } else {
                if (shortcut_owner && kbd_down(&shortcut, key))
                    finish_shortcut(&global_release);
                kbd_set(&suppression, key, FALSE);
                kbd_set(&excluded, key, FALSE);
            }
            update_ordinary();
        }
    }
    cuis_input_unlock(flags);
    return consumed;
}

BOOL cuis_keyboard_down(unsigned key)
{
    UQUAD flags = cuis_input_lock();
    BOOL down = kbd_down(&physical,key) != 0;
    cuis_input_unlock(flags);
    return down;
}

ULONG cuis_keyboard_pointer_modifiers(void)
{
    return (kbd_down(&physical,0x38) ? CUIS_MOD_LEFT_ALT : 0) |
           (kbd_down(&physical,KBD_RIGHT_ALT) ? CUIS_MOD_RIGHT_ALT : 0) |
           (kbd_down(&physical,KBD_LEFT_META) || kbd_down(&physical,KBD_RIGHT_META) ? CUIS_MOD_META : 0) |
           (keyboard_caps_state() ? CUIS_MOD_CAPS : 0);
}

void cuis_keyboard_retire(struct cuis_client *client)
{
    XEP_CLIENT *subscription;

    for (subscription = xep_first(keyboard_provider); subscription; subscription = xep_next(subscription)) {
        KEYBOARD_READER *reader = xep_context(subscription);

        if (reader->client != client) continue;
        if (shortcut_owner == subscription) finish_shortcut(&global_cancel);
        reader->client = NULL;
        xep_retire(subscription);
    }
}

static BOOL keyboard_may_open(void)
{
    return cuis_keyboard_context(UINT32_MAX) != NULL;
}

static LONG keyboard_bind(XEP_CLIENT *subscription)
{
    KEYBOARD_READER *reader = xep_context(subscription);

    reader->client = cuis_keyboard_context(UINT32_MAX);
    if (!reader->client) return EACCDN;
    publish(subscription, reader->client == focus ? &ordinary : &(KBD_STATE){0});
    return E_OK;
}

static void keyboard_unbind(XEP_CLIENT *subscription)
{
    if (shortcut_owner == subscription) shortcut_owner = NULL;
}

static void keyboard_recover(XEP_CLIENT *subscription)
{
    const KEYBOARD_READER *reader = xep_context(subscription);

    publish(subscription, &ordinary_cancel);
    publish(subscription, &global_cancel);
    publish(subscription, reader->client && reader->client == focus ? &ordinary : &(KBD_STATE){0});
    publish(subscription, shortcut_owner == subscription ? &shortcut : &global_release);
}

static void keyboard_consumed(XEP_CLIENT *subscription, const void *data)
{
    KEYBOARD_READER *reader = xep_context(subscription);
    const KEYBOARD_RECORD *record = data;

    if (!record->state.bytes[0]) reader->delivered_caps = record->caps;
}

static BOOL eligible(const KBD_STATE *chord)
{
    unsigned key;
    BOOL trigger = FALSE;

    if (chord->bytes[0] || (chord->bytes[1] & 1)) return FALSE;
    if (!((global_policy & KBD_ALLOW_CTRL) &&
          (kbd_down(chord, 0x1d) || kbd_down(chord, KBD_RIGHT_CONTROL))) &&
        !((global_policy & KBD_ALLOW_META) &&
          (kbd_down(chord, KBD_LEFT_META) || kbd_down(chord, KBD_RIGHT_META)))) return FALSE;
    /* Reserve the BIOS reset combinations. */
    if (kbd_down(chord, 0x53) &&
        (kbd_down(chord, 0x38) || kbd_down(chord, KBD_RIGHT_ALT))) return FALSE;
    for (key = 1; key < KBD_KEY_LIMIT; key++) {
        if (!kbd_down(chord, key)) continue;
        if (!assigned_key(key)) return FALSE;
        if (key != 0x1d && key != 0x2a && key != 0x36 && key != 0x38 && key != 0x3a &&
            (key < KBD_RIGHT_CONTROL || key > KBD_RIGHT_META)) trigger = TRUE;
    }
    return trigger;
}

static LONG set_global_policy(ULONG policy)
{
    XEP_CLIENT *subscription;
    unsigned i;

    if (!CONF_CUIS_GLOBAL_SHORTCUTS || kproc_effective_uid(run)) return EACCDN;
    if (policy & ~(KBD_ALLOW_CTRL | KBD_ALLOW_META)) return EINVAL;
    global_policy = policy;
    for (subscription = xep_first(keyboard_provider); subscription; subscription = xep_next(subscription)) {
        KEYBOARD_READER *reader = xep_context(subscription);

        if (!reader->client) continue;
        for (i = 0; i < KBD_CHORD_LIMIT; i++) {
            KBD_STATE *pattern = &reader->chords[i];
            if (!eligible(pattern)) {
                if (shortcut_owner == subscription &&
                    !memcmp(&pattern->bytes[1], &shortcut.bytes[1], sizeof(*pattern) - 1))
                    finish_shortcut(&global_cancel);
                *pattern = (KBD_STATE){0};
            }
        }
    }
    return E_OK;
}

static LONG registration(XEP_CLIENT *subscription, UWORD command, const KBD_STATE *chord)
{
    KEYBOARD_READER *reader = xep_context(subscription);
    XEP_CLIENT *other;
    unsigned i, free_slot = KBD_CHORD_LIMIT;

    if (!global_policy) return EACCDN;
    if (!eligible(chord)) return EINVAL;
    for (other = xep_first(keyboard_provider); other; other = xep_next(other)) {
        KEYBOARD_READER *candidate = xep_context(other);

        if (!candidate->client || (command == KBD_UNREGISTER_GLOBAL && other != subscription)) continue;
        for (i = 0; i < KBD_CHORD_LIMIT; i++) {
            KBD_STATE *pattern = &candidate->chords[i];
            if (other == subscription && !kbd_has_keys(pattern)) free_slot = i;
            if (memcmp(chord, pattern, sizeof(*chord))) continue;
            if (command == KBD_REGISTER_GLOBAL) return EACCDN;
            if (shortcut_owner == subscription &&
                !memcmp(&chord->bytes[1], &shortcut.bytes[1], sizeof(*chord) - 1))
                finish_shortcut(&global_cancel);
            *pattern = (KBD_STATE){0};
            return E_OK;
        }
    }
    if (command == KBD_UNREGISTER_GLOBAL) return EFILNF;
    if (free_slot == KBD_CHORD_LIMIT) return ENHNDL;
    reader->chords[free_slot] = *chord;
    return E_OK;
}

static LONG keyboard_control_spec(UWORD command, XFS_IOCTL_SPEC *spec)
{
    if (command == KBD_BIND_SESSION || command == KBD_GLOBAL_POLICY)
        *spec = (XFS_IOCTL_SPEC){.kind = XFS_IOCTL_IN, .size = sizeof(ULONG)};
    else if (command == KBD_GET_CAPS)
        *spec = (XFS_IOCTL_SPEC){.kind = XFS_IOCTL_OUT, .size = sizeof(ULONG)};
    else if (command == KBD_REGISTER_GLOBAL || command == KBD_UNREGISTER_GLOBAL)
        *spec = (XFS_IOCTL_SPEC){.kind = XFS_IOCTL_IN, .size = sizeof(KBD_STATE)};
    else return EINVFN;
    return E_OK;
}

static LONG keyboard_control(XEP_CLIENT *subscription, UWORD command, void *data, ULONG bytes)
{
    KEYBOARD_READER *reader = xep_context(subscription);

    if (command == KBD_GET_CAPS && bytes == sizeof(ULONG)) {
        if (!xep_started(subscription) || !xep_reader_thread(subscription)) return EACCDN;
        *(ULONG *)data = reader->delivered_caps != 0;
        return E_OK;
    }
    if (!reader->client) return EACCDN;
    if (command == KBD_BIND_SESSION && bytes == sizeof(ULONG)) {
        struct cuis_client *client = cuis_keyboard_context(*(const ULONG *)data);

        if (xep_started(subscription) || !client) return EACCDN;
        reader->client = client;
        xep_reset(subscription);
        publish(subscription, client == focus ? &ordinary : &(KBD_STATE){0});
        return E_OK;
    }
    if (command == KBD_GLOBAL_POLICY && bytes == sizeof(ULONG))
        return set_global_policy(*(const ULONG *)data);
    if ((command == KBD_REGISTER_GLOBAL || command == KBD_UNREGISTER_GLOBAL) &&
        bytes == sizeof(KBD_STATE)) {
        xep_start(subscription);
        return registration(subscription, command, data);
    }
    return EINVFN;
}

#if CONF_WITH_X86_64_MEMTEST
static void keyboard_before_wait(void) { cuis_input_test_wait(0); }
#endif

static const XEP_OPS keyboard_ops = {
    .version = XEP_VERSION, .size = sizeof(XEP_OPS), .name = "kbd",
    .flags = XEP_PROCESS_PRIVATE | XEP_SINGLE_READER | XEP_OVERFLOW_RESET,
    .read_size = sizeof(KBD_STATE), .record_size = sizeof(KEYBOARD_RECORD),
    .capacity = KBD_QUEUE_CAPACITY, .max_clients = KBD_READER_LIMIT, .client_size = sizeof(KEYBOARD_READER),
    .may_open = keyboard_may_open, .bind = keyboard_bind, .unbind = keyboard_unbind,
    .recover = keyboard_recover,
    .consumed = keyboard_consumed, .ioctl_spec = keyboard_control_spec, .ioctl = keyboard_control,
#if CONF_WITH_X86_64_MEMTEST
    .before_wait = keyboard_before_wait,
#endif
    .idle = cuis_input_idle
};

void cuis_keyboard_init(void)
{
    if (!keyboard_provider && xep_register(&keyboard_ops, &keyboard_provider) < 0)
        panic("Cannot register the keyboard event provider");
}
