/* Native XIF registration interface. GPL version 2 or later. */
#ifndef PTOS_XIF_H
#define PTOS_XIF_H

#include "portab.h"

#ifndef _cdecl
#if defined(__m68k__) && defined(__FASTCALL__)
#define _cdecl __attribute__((__cdecl__))
#else
#define _cdecl
#endif
#endif

#define PTOS_XIF_NAME_SIZE 16
#define PTOS_XIF_MAX_INTERFACES 8
#define PTOS_XIF_ETH_ADDR_SIZE 6
#define HWTYPE_ETH 1

/* FreeMiNT source fields for Ethernet registration. The driver owns this
 * object and keeps these fields unchanged while it is registered. */
struct hwaddr {
    short len;
    union {
        unsigned char bytes[10];
        unsigned short words[5];
        unsigned long longs[2];
    } adr;
};

struct netif {
    char name[PTOS_XIF_NAME_SIZE];
    short unit;
    short hwtype;
    unsigned long mtu;
    struct hwaddr hwlocal;
};

/* Kernel snapshot, copied under the registry lock. Scope IDs use id;
 * callers do not receive a pointer to a driver object. */
struct ptos_xif_info {
    ULONG id;
    char name[PTOS_XIF_NAME_SIZE];
    WORD unit;
    UWORD mtu;
    UBYTE address[PTOS_XIF_ETH_ADDR_SIZE];
    BOOL carrier;
};

long _cdecl if_register(struct netif *nif);
/* Stop the driver's IRQ source before unregistering and reusing its object. */
long _cdecl if_deregister(struct netif *nif);
short _cdecl if_getfreeunit(char *name);

ULONG ptos_xif_id(const struct netif *nif);
BOOL ptos_xif_get(ULONG id, struct ptos_xif_info *info);
/* Copy the interface with the lowest ID greater than after. Start at zero. */
BOOL ptos_xif_next(ULONG after, struct ptos_xif_info *info);
/* May be called from a driver IRQ. A new interface starts with no carrier. */
BOOL ptos_xif_set_carrier(const struct netif *nif, BOOL carrier);

#endif
