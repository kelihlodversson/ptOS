/* Native XIF registration and interface identity. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "kowner.h"
#include "string.h"
#include "xif_internal.h"

#define XIF_ETH_MIN_MTU 68

struct xif_entry {
    struct netif *driver;
    struct ptos_xif_info info;
    XIF_FRAME_OUTPUT output_frame;
    BOOL transmitting, receive_enabled;
};

static struct xif_entry interfaces[PTOS_XIF_MAX_INTERFACES];
static ULONG next_id = 1;

static BOOL valid_name(const char *name)
{
    unsigned i;

    if (!name || !name[0])
        return FALSE;
    for (i = 0; i < PTOS_XIF_NAME_SIZE; i++) {
        UBYTE ch = name[i];

        if (!ch)
            return TRUE;
        if (ch <= ' ' || ch >= 127 || ch == '/' || ch == ':')
            return FALSE;
    }
    return FALSE;
}

/* All entry searches run with local interrupts masked. */
static struct xif_entry *find_driver(const struct netif *nif)
{
    unsigned i;

    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        if (interfaces[i].driver && interfaces[i].driver == nif)
            return &interfaces[i];
    }
    return NULL;
}

static struct xif_entry *find_id(ULONG id)
{
    unsigned i;

    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        if (interfaces[i].driver && interfaces[i].info.id == id)
            return &interfaces[i];
    }
    return NULL;
}

long ptos_xif_register(struct netif *nif, const struct ptos_xif_extensions *extensions)
{
    struct xif_entry *empty = NULL;
    long result;
    uintptr_t irq;
    unsigned i;

    if (!nif || !valid_name(nif->name) || nif->unit < 0)
        return EINVAL;
    if (nif->hwtype != HWTYPE_ETH)
        return EAFNOSUPPORT;
    if (nif->hwlocal.len != PTOS_XIF_ETH_ADDR_SIZE ||
        nif->mtu < XIF_ETH_MIN_MTU || nif->mtu > PTOS_XIF_ETH_MTU_MAX)
        return EINVAL;
    if (extensions && (extensions->size < sizeof(*extensions) ||
                       extensions->version != PTOS_XIF_EXT_VERSION ||
                       extensions->capabilities != PTOS_XIF_EXT_TX_FRAME ||
                       !extensions->output_frame))
        return EINVAL;

    irq = kowner_irq_save();
    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        struct xif_entry *entry = &interfaces[i];

        if (entry->driver == nif || (entry->driver && entry->info.unit == nif->unit &&
                                      !strcmp(entry->info.name, nif->name))) {
            result = EEXIST;
            goto done;
        }
        if (!entry->driver && !empty)
            empty = entry;
    }
    if (!empty) {
        result = ENOSPC;
    } else if (!next_id) {
        result = EOVERFLOW;
    } else {
        nif->snd = (struct ifq){.maxqlen = nif->snd.maxqlen};
        nif->rcv = (struct ifq){.maxqlen = nif->rcv.maxqlen};
        empty->info.id = next_id++;
        empty->info.unit = nif->unit;
        empty->info.mtu = nif->mtu;
        strcpy(empty->info.name, nif->name);
        memcpy(empty->info.address, nif->hwlocal.adr.bytes, sizeof(empty->info.address));
        if (extensions)
            empty->output_frame = extensions->output_frame;
        empty->receive_enabled = !CONF_WITH_NATIVE_IP;
        empty->driver = nif;
        result = E_OK;
    }

done:
    kowner_irq_restore(irq);
    return result;
}

long _cdecl if_register(struct netif *nif)
{
    return ptos_xif_register(nif, NULL);
}

long _cdecl if_deregister(struct netif *nif)
{
    uintptr_t irq = kowner_irq_save();
    struct xif_entry *entry = find_driver(nif);

    if (entry && entry->transmitting)
        entry = NULL;
    if (entry) {
        if_flushq(&nif->snd);
        if_flushq(&nif->rcv);
        memset(entry, 0, sizeof(*entry));
    }
    kowner_irq_restore(irq);
    return entry != NULL;
}

short _cdecl if_getfreeunit(char *name)
{
    int next_unit = 0;
    uintptr_t irq;
    unsigned i;

    if (!valid_name(name))
        return EINVAL;
    irq = kowner_irq_save();
    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        const struct xif_entry *entry = &interfaces[i];

        if (entry->driver && entry->info.unit >= next_unit && !strcmp(entry->info.name, name))
            next_unit = entry->info.unit + 1;
    }
    kowner_irq_restore(irq);
    return next_unit > INT16_MAX ? ERANGE : next_unit;
}

ULONG ptos_xif_id(const struct netif *nif)
{
    uintptr_t irq = kowner_irq_save();
    const struct xif_entry *entry = find_driver(nif);
    ULONG id = entry ? entry->info.id : 0;

    kowner_irq_restore(irq);
    return id;
}

BOOL ptos_xif_get(ULONG id, struct ptos_xif_info *info)
{
    uintptr_t irq = kowner_irq_save();
    const struct xif_entry *entry = find_id(id);

    if (entry)
        *info = entry->info;
    kowner_irq_restore(irq);
    return entry != NULL;
}

BOOL ptos_xif_next(ULONG after, struct ptos_xif_info *info)
{
    uintptr_t irq = kowner_irq_save();
    const struct xif_entry *next = NULL;
    unsigned i;

    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        const struct xif_entry *entry = &interfaces[i];

        if (entry->driver && entry->info.id > after && (!next || entry->info.id < next->info.id))
            next = entry;
    }
    if (next)
        *info = next->info;
    kowner_irq_restore(irq);
    return next != NULL;
}

BOOL ptos_xif_set_carrier(const struct netif *nif, BOOL carrier)
{
    uintptr_t irq = kowner_irq_save();
    struct xif_entry *entry = find_driver(nif);

    if (entry)
        entry->info.carrier = carrier != FALSE;
    kowner_irq_restore(irq);
    return entry != NULL;
}

BOOL ptos_xif_set_receive_enabled(ULONG id, BOOL enabled)
{
    uintptr_t irq = kowner_irq_save();
    struct xif_entry *entry = find_id(id);

    if (entry) {
        entry->receive_enabled = enabled;
        if (!enabled)
            if_flushq(&entry->driver->rcv);
    }
    kowner_irq_restore(irq);
    return entry != NULL;
}

LONG xif_enqueue_frame(struct netif *nif, BUF *buf, unsigned payload_length)
{
    uintptr_t irq = kowner_irq_save();
    struct xif_entry *entry = find_driver(nif);
    LONG result;

    if (entry && entry->receive_enabled && payload_length <= entry->info.mtu) {
        result = if_enqueue(&nif->rcv, buf, IF_PRIORITIES - 1);
    } else {
        buf_deref(buf, BUF_ATOMIC);
        if (!entry)
            result = EUNDEV;
        else if (payload_length > entry->info.mtu)
            result = EMSGSIZE;
        else
            result = EACCDN;
    }
    if (entry) {
        if (result == E_OK)
            entry->info.in_packets++;
        else
            entry->info.in_errors++;
    }
    kowner_irq_restore(irq);
    return result;
}

void xif_input_error(struct netif *nif)
{
    uintptr_t irq = kowner_irq_save();
    struct xif_entry *entry = find_driver(nif);

    if (entry)
        entry->info.in_errors++;
    kowner_irq_restore(irq);
}

void xif_output_error(ULONG id)
{
    uintptr_t irq = kowner_irq_save();
    struct xif_entry *entry = find_id(id);

    if (entry)
        entry->info.out_errors++;
    kowner_irq_restore(irq);
}

BUF *ptos_xif_recv(ULONG id)
{
    uintptr_t irq = kowner_irq_save();
    const struct xif_entry *entry = find_id(id);
    BUF *buf = entry ? if_dequeue(&entry->driver->rcv) : NULL;

    kowner_irq_restore(irq);
    return buf;
}

static LONG call_output(const struct xif_entry *entry, BUF *buf)
{
    char destination[PTOS_XIF_ETH_ADDR_SIZE];
    short type;

    if (entry->output_frame)
        return entry->output_frame(entry->driver, buf);
    type = eth_remove_hdr(buf);
    memcpy(destination, buf->ethernet_header, sizeof(destination));
    return entry->driver->output(entry->driver, buf, destination, sizeof(destination), type);
}

LONG xif_transmit_frame(ULONG id, BUF *buf, unsigned payload_length)
{
    uintptr_t irq = kowner_irq_save();
    struct xif_entry *entry = find_id(id);
    LONG result = E_OK;

    if (!entry || !entry->info.carrier)
        result = EUNDEV;
    else if (payload_length > entry->info.mtu)
        result = EMSGSIZE;
    else if (!entry->output_frame && !entry->driver->output)
        result = EOPNOTSUPP;
    else if (entry->transmitting)
        result = EAGAIN;
    else
        entry->transmitting = TRUE;
    if (entry && result != E_OK)
        entry->info.out_errors++;
    kowner_irq_restore(irq);
    if (result != E_OK) {
        buf_deref(buf, BUF_NORMAL);
        return result;
    }

    result = call_output(entry, buf);
    irq = kowner_irq_save();
    if (result == E_OK)
        entry->info.out_packets++;
    else
        entry->info.out_errors++;
    entry->transmitting = FALSE;
    kowner_irq_restore(irq);
    return result;
}
