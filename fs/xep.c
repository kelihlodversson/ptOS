/* Shared event-provider registry and descriptor queues. SPDX-License-Identifier: GPL-2.0-or-later */
#include "emutos.h"
#include "fpipe.h"
#include "fpoll_kernel.h"
#include "fs.h"
#include "gemerror.h"
#include "kheap.h"
#include "ksched.h"
#include "kproc.h"
#include "kthread.h"
#include "string.h"
#include "uaccess.h"
#include "vfat_name.h"
#include "xep.h"
#include "../bdos/native_sched_backend.h"

#define XEP_PROVIDER_LIMIT 16U
#define XEP_READER_LIMIT 64U
#define XEP_CLIENT_BUDGET 8192U
#define XEP_PROVIDER_BUDGET (128U * 1024U)
#define XEP_NODE_BASE 0x40000000UL

extern PD *run;

struct xep_provider {
    const XEP_OPS *ops;
    XEP_CLIENT *clients;
    ULONG node, refs;
    unsigned count;
    BOOL registered;
};

struct xep_client {
    XEP_PROVIDER *provider;
    XEP_CLIENT *next;
    KPROC *owner;
    PD *basepage;
    unsigned head, count;
    ULONG reader_tid;
    BOOL overflow, retired, recovering, started, reading;
    UBYTE *queue;
    UBYTE data[] __attribute__((aligned(__alignof__(UQUAD))));
};

static XEP_PROVIDER providers[XEP_PROVIDER_LIMIT];
static ULONG next_node = XEP_NODE_BASE;

static unsigned context_size(const XEP_OPS *ops)
{
    const unsigned alignment = __alignof__(UQUAD);
    return (ops->client_size + alignment - 1) & ~(alignment - 1);
}

static unsigned client_size(const XEP_OPS *ops)
{
    return sizeof(XEP_CLIENT) + context_size(ops) + ops->capacity * ops->record_size;
}

static BOOL valid_name(const char *name)
{
    unsigned n;

    if (!name || !*name) return FALSE;
    for (n = 0; name[n]; n++) {
        char c = name[n];
        if (n == XEP_NAME_MAX || !((c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_')) return FALSE;
    }
    return TRUE;
}

LONG xep_register(const XEP_OPS *ops, XEP_PROVIDER **out)
{
    XEP_PROVIDER *slot = NULL;
    uintptr_t irq;
    unsigned i;
    LONG result = ENHNDL;

    if (!out || !ops || ops->version != XEP_VERSION || ops->size < sizeof(*ops) ||
        !valid_name(ops->name) || !ops->read_size || ops->read_size > ops->record_size ||
        !ops->capacity || ops->capacity > XEP_CLIENT_BUDGET || ops->record_size > XEP_CLIENT_BUDGET ||
        ops->client_size > XEP_CLIENT_BUDGET || !ops->max_clients || ops->max_clients > XEP_READER_LIMIT ||
        client_size(ops) > XEP_CLIENT_BUDGET || client_size(ops) * ops->max_clients > XEP_PROVIDER_BUDGET ||
        (ops->flags & ~(XEP_PROCESS_PRIVATE | XEP_SINGLE_READER | XEP_OVERFLOW_RESET))) return EINVAL;
    irq = kowner_irq_save();
    for (i = 0; i < XEP_PROVIDER_LIMIT; i++) {
        XEP_PROVIDER *provider = &providers[i];

        if (provider->registered && !strcmp(provider->ops->name, ops->name)) {
            result = EACCDN;
            goto done;
        }
        if (!provider->refs && !slot) slot = provider;
    }
    if (slot && next_node < 0x7fffffffUL) {
        *slot = (XEP_PROVIDER){.ops = ops, .node = next_node++, .refs = 1, .registered = TRUE};
        *out = slot;
        result = E_OK;
    }
done:
    kowner_irq_restore(irq);
    return result;
}

void xep_unregister(XEP_PROVIDER *provider)
{
    uintptr_t irq = kowner_irq_save();
    XEP_CLIENT *client;

    provider->registered = FALSE;
    for (client = provider->clients; client; client = client->next) xep_retire(client);
    provider->refs--;
    kowner_irq_restore(irq);
}

static LONG hold_locked(XEP_PROVIDER *provider)
{
    if (provider->refs == UINT32_MAX) return ENSMEM;
    provider->refs++;
    return E_OK;
}

LONG xep_hold(XEP_PROVIDER *provider)
{
    uintptr_t irq = kowner_irq_save();
    LONG result = hold_locked(provider);

    kowner_irq_restore(irq);
    return result;
}

void xep_release(XEP_PROVIDER *provider)
{
    uintptr_t irq = kowner_irq_save();

    provider->refs--;
    kowner_irq_restore(irq);
}

LONG xep_lookup(const char *name, XEP_PROVIDER **out)
{
    uintptr_t irq = kowner_irq_save();
    LONG result = EFILNF;
    unsigned i;

    for (i = 0; i < XEP_PROVIDER_LIMIT; i++) {
        XEP_PROVIDER *provider = &providers[i];

        if (!provider->registered || !vfat_equal(name, provider->ops->name)) continue;
        result = hold_locked(provider);
        if (!result) *out = provider;
        break;
    }
    kowner_irq_restore(irq);
    return result;
}

LONG xep_next_provider(unsigned *index, XEP_PROVIDER **out)
{
    uintptr_t irq = kowner_irq_save();
    LONG result = ENMFIL;
    unsigned i;

    for (i = *index; i < XEP_PROVIDER_LIMIT; i++) {
        XEP_PROVIDER *provider = &providers[i];

        if (!provider->registered) continue;
        result = hold_locked(provider);
        if (!result) {
            *index = i;
            *out = provider;
        }
        break;
    }
    kowner_irq_restore(irq);
    return result;
}

const char *xep_name(const XEP_PROVIDER *provider) { return provider->ops->name; }
ULONG xep_node(const XEP_PROVIDER *provider) { return provider->node; }
UWORD xep_device_number(const XEP_PROVIDER *provider) { return 0x300 + (provider - providers); }
BOOL xep_process_private(const XEP_PROVIDER *provider)
{
    return (provider->ops->flags & XEP_PROCESS_PRIVATE) != 0;
}

XEP_CLIENT *xep_first(const XEP_PROVIDER *provider) { return provider ? provider->clients : NULL; }
XEP_CLIENT *xep_next(const XEP_CLIENT *client) { return client->next; }
void *xep_context(const XEP_CLIENT *client) { return (void *)client->data; }
BOOL xep_started(const XEP_CLIENT *client) { return client->started; }
void xep_start(XEP_CLIENT *client) { client->started = TRUE; }

static ULONG reader_tid(void) { return kthread_tid(ksched_exit_thread(run)); }
BOOL xep_reader_thread(const XEP_CLIENT *client) { return client->reader_tid == reader_tid(); }

void xep_reset(XEP_CLIENT *client)
{
    client->head = client->count = 0;
    client->overflow = FALSE;
}

void xep_retire(XEP_CLIENT *client)
{
    client->retired = TRUE;
    fpoll_notify();
}

LONG xep_deliver(XEP_CLIENT *client, const void *record)
{
    const XEP_OPS *ops = client->provider->ops;
    unsigned tail;

    if (client->retired && !client->recovering) return EACCDN;
    if (client->overflow) return EOVERFLOW;
    if (client->count == ops->capacity) {
        if (!(ops->flags & XEP_OVERFLOW_RESET)) return EAGAIN;
        client->head = client->count = 0;
        client->overflow = TRUE;
        fpoll_notify();
        return EOVERFLOW;
    }
    tail = client->head + client->count;
    if (tail >= ops->capacity) tail -= ops->capacity;
    memcpy(client->queue + tail * ops->record_size, record, ops->record_size);
    client->count++;
    fpoll_notify();
    return E_OK;
}

LONG xep_publish(XEP_PROVIDER *provider, const void *record)
{
    XEP_CLIENT *client;
    LONG result = E_OK;

    for (client = xep_first(provider); client; client = client->next) {
        LONG delivered;

        if (client->retired || (provider->ops->matches && !provider->ops->matches(client, record))) continue;
        delivered = xep_deliver(client, record);
        if (!result && delivered < 0) result = delivered;
    }
    return result;
}

static XEP_CLIENT *client_of(const FILEPTR *file)
{
    return (XEP_CLIENT *)(uintptr_t)file->devinfo;
}

static BOOL owns_client(const XEP_CLIENT *client)
{
    return !client->owner || (client->basepage == run && kproc_live_pd(client->owner) == run);
}

static LONG open_allowed(const XEP_PROVIDER *provider)
{
    if (!provider->registered) return EUNDEV;
    if (provider->ops->may_open && !provider->ops->may_open()) return EACCDN;
    return E_OK;
}

static long _cdecl xep_open(FILEPTR *file)
{
    XEP_PROVIDER *provider = (XEP_PROVIDER *)(uintptr_t)file->fc.index;
    const XEP_OPS *ops = provider->ops;
    XEP_CLIENT *client;
    uintptr_t irq;
    LONG result;

    if ((file->flags & MODE_FAC) != RO_MODE) return EACCDN;
    /* Reserve the quota before allocation. Include any open in progress so
     * multiple preempted opens cannot exceed the provider's memory limit. */
    irq = kowner_irq_save();
    result = open_allowed(provider);
    if (!result && provider->count == ops->max_clients) result = ENHNDL;
    if (!result) provider->count++;
    kowner_irq_restore(irq);
    if (result) return result;

    client = kalloc(client_size(ops));
    if (!client) {
        result = ENSMEM;
        goto cancel;
    }
    memset(client, 0, sizeof(*client) + ops->client_size);
    client->provider = provider;
    client->queue = client->data + context_size(ops);
    if (xep_process_private(provider)) {
        client->owner = kproc_retain(run);
        if (!client->owner) {
            result = EACCDN;
            goto free_client;
        }
        client->basepage = run;
    }
    irq = kowner_irq_save();
    /* Allocation may let the provider or the opening PROCESS retire. */
    result = open_allowed(provider);
    if (!result && !owns_client(client)) result = EACCDN;
    if (!result && ops->bind) result = ops->bind(client);
    if (!result) {
        client->next = provider->clients;
        provider->clients = client;
        file->devinfo = (long)(uintptr_t)client;
    }
    kowner_irq_restore(irq);
    if (!result) return E_OK;
    if (client->owner) kproc_release(client->owner);
free_client:
    kfree(client);
cancel:
    irq = kowner_irq_save();
    provider->count--;
    kowner_irq_restore(irq);
    return result;
}

static long _cdecl xep_close(FILEPTR *file, int pid)
{
    XEP_CLIENT *client = client_of(file), **link;
    XEP_PROVIDER *provider = client->provider;
    uintptr_t irq = kowner_irq_save();

    (void)pid;
    if (provider->ops->unbind) provider->ops->unbind(client);
    for (link = &provider->clients; *link != client; link = &(*link)->next) ;
    *link = client->next;
    kowner_irq_restore(irq);
    if (client->owner) kproc_release(client->owner);
    kfree(client);
    irq = kowner_irq_save();
    provider->count--;
    kowner_irq_restore(irq);
    return E_OK;
}

LONG xep_ready(const FILEPTR *file, UWORD events)
{
    XEP_CLIENT *client = client_of(file);
    uintptr_t irq = kowner_irq_save();
    LONG ready = 0;

    if (!owns_client(client) || client->overflow) ready = FS_READY_ERROR;
    else if (client->count) ready = events & FS_READY_READ;
    else if (client->retired) ready = FS_READY_HANGUP;
    kowner_irq_restore(irq);
    return ready;
}

/* Admission authenticates the reader. The scheduler evaluates this
 * predicate on its controller stack with the OFD still pinned by XFS. */
static BOOL xep_readable(void *argument)
{
    FILEPTR *file = argument;
    XEP_CLIENT *client = client_of(file);

    return client->count || client->overflow || client->retired || (file->flags & GEMDOS_O_NDELAY);
}

static LONG copy_record(XEP_CLIENT *client, KPROC_USER_COPY *copy, BOOL first)
{
    const XEP_OPS *ops = client->provider->ops;
    const void *record;

    if (client->overflow) {
        if (first) {
            xep_reset(client);
            if (ops->recover) {
                client->recovering = TRUE;
                ops->recover(client);
                client->recovering = FALSE;
            }
        }
        return EOVERFLOW;
    }
    if (!client->count) return client->retired ? 0 : EAGAIN;
    record = client->queue + client->head * ops->record_size;
    if (!kproc_user_copy_write(copy, record)) return EIMBA;
    if (ops->consumed) ops->consumed(client, record);
    if (++client->head == ops->capacity) client->head = 0;
    if (!--client->count && client->retired) fpoll_notify();
    return ops->read_size;
}

static LONG wait_for_record(FILEPTR *file, const XEP_OPS *ops)
{
    uintptr_t irq;
    KSCHED_WAIT_RESULT result = KSCHED_WAIT_READY;

    if (ops->before_wait) ops->before_wait();
    irq = kowner_irq_save();
    if (ksched_cancellation_pending()) result = KSCHED_WAIT_CANCELLED;
    else if (!xep_readable(file)) {
        result = ksched_wait_cancelable(xep_readable, file);
        if (result == KSCHED_WAIT_UNMANAGED) {
            if (ops->idle) ops->idle();
            else native_sched_wait_irq();
        }
    }
    kowner_irq_restore(irq);
    return result == KSCHED_WAIT_CANCELLED ? EACCDN : E_OK;
}

LONG xep_read(FILEPTR *file, VADDR address, LONG bytes)
{
    XEP_CLIENT *client = client_of(file);
    const XEP_OPS *ops = client->provider->ops;
    const LONG size = ops->read_size;
    uintptr_t irq;
    LONG done = 0, result = E_OK;
    ULONG tid;

    if (!bytes) return 0;
    if (bytes < size || bytes % size) return EINVAL;
    irq = kowner_irq_save();
    tid = reader_tid();
    if (!owns_client(client) || client->reading || ((ops->flags & XEP_SINGLE_READER) &&
        client->reader_tid && client->reader_tid != tid)) {
        kowner_irq_restore(irq);
        return EACCDN;
    }
    client->reader_tid = tid;
    client->started = client->reading = TRUE;
    kowner_irq_restore(irq);
    while (done < bytes) {
        KPROC_USER_COPY copy = {0};
        BOOL ready;

        result = kproc_user_copy_begin(&copy, address + done, size, TRUE);
        if (result) break;
        irq = kowner_irq_save();
        result = copy_record(client, &copy, !done);
        ready = xep_readable(file);
        kowner_irq_restore(irq);
        kproc_user_copy_end(&copy);
        if (result > 0) {
            done += result;
            if (!ready) break;
        } else if (result == EAGAIN && !done && !(file->flags & GEMDOS_O_NDELAY)) {
            result = wait_for_record(file, ops);
            if (result) break;
        } else break;
    }
    irq = kowner_irq_save();
    client->reading = FALSE;
    kowner_irq_restore(irq);
    /* XFS unpins the OFD before GEMDOS delivers process cancellation. */
    return done ? done : result;
}

LONG xep_ioctl_spec(const FILEPTR *file, UWORD command, XFS_IOCTL_SPEC *spec)
{
    const XEP_OPS *ops = client_of(file)->provider->ops;

    if (command == GEMDOS_F_SETFL) {
        *spec = (XFS_IOCTL_SPEC){.kind = XFS_IOCTL_SCALAR};
        return E_OK;
    }
    return ops->ioctl_spec ? ops->ioctl_spec(command, spec) : EINVFN;
}

LONG xep_ioctl(FILEPTR *file, UWORD command, void *data, ULONG bytes)
{
    XEP_CLIENT *client = client_of(file);
    const XEP_OPS *ops = client->provider->ops;
    uintptr_t irq = kowner_irq_save();
    LONG result = EACCDN;

    if (owns_client(client)) {
        if (command == GEMDOS_F_SETFL && bytes == sizeof(ULONG)) {
            file->flags = (file->flags & ~GEMDOS_O_NDELAY) | (*(const ULONG *)data & GEMDOS_O_NDELAY);
            fpoll_notify();
            result = E_OK;
        } else if (!client->provider->registered) result = EUNDEV;
        else result = ops->ioctl ? ops->ioctl(client, command, data, bytes) : EINVFN;
    }
    kowner_irq_restore(irq);
    return result;
}

const DEVDRV xep_device = {.open = xep_open, .close = xep_close};
