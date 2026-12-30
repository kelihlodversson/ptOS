/* Native XIF registration and interface identity. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "kowner.h"
#include "ptos_xif.h"
#include "string.h"

#define XIF_ETH_MIN_MTU 68
#define XIF_ETH_MAX_MTU 1500

struct xif_entry {
    const struct netif *driver;
    struct ptos_xif_info info;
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

long _cdecl if_register(struct netif *nif)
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
        nif->mtu < XIF_ETH_MIN_MTU || nif->mtu > XIF_ETH_MAX_MTU)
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
        empty->driver = nif;
        result = E_OK;
    }

done:
    kowner_irq_restore(irq);
    return result;
}

long _cdecl if_deregister(struct netif *nif)
{
    uintptr_t irq = kowner_irq_save();
    struct xif_entry *entry = find_driver(nif);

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
    unsigned i;

    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        if (interfaces[i].driver && interfaces[i].info.id == id) {
            *info = interfaces[i].info;
            break;
        }
    }
    kowner_irq_restore(irq);
    return i < PTOS_XIF_MAX_INTERFACES;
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
