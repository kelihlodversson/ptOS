/* Native XIF registration interface. GPL version 2 or later. */
#ifndef PTOS_XIF_H
#define PTOS_XIF_H

#include "ptos_xif_core.h"

/* FreeMiNT source fields for Ethernet registration. The driver owns this
 * object and keeps its identity fields unchanged while registered. */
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
    struct ifq snd, rcv;
    long _cdecl (*output)(struct netif *, BUF *, const char *, short, short);
};

#define PTOS_XIF_EXT_VERSION 1
#define PTOS_XIF_EXT_TX_FRAME 1UL

typedef long _cdecl (*XIF_FRAME_OUTPUT)(struct netif *nif, BUF *buf);

struct ptos_xif_extensions {
    UWORD version, size;
    ULONG capabilities;
    XIF_FRAME_OUTPUT output_frame;
};

/* Output callbacks consume the submitted reference on every return path.
 * Registration copies the optional extension. The driver owns nif. */
long ptos_xif_register(struct netif *nif, const struct ptos_xif_extensions *extensions);
long _cdecl if_register(struct netif *nif);
/* Quiesce the driver's IRQ/DMA before removal. A transmit callback in flight
 * defers removal. The object can be retired after if_deregister returns one. */
long _cdecl if_deregister(struct netif *nif);
short _cdecl if_getfreeunit(char *name);

/* Build consumes the caller's reference on failure. Remove advances dstart
 * and saves the full header for if_input. A zero return leaves BUF unchanged. */
BUF *_cdecl eth_build_hdr(BUF *buf, struct netif *nif, const char *destination, short type);
short _cdecl eth_remove_hdr(BUF *buf);
/* Both receive entry points consume a submitted BUF on success or error.
 * if_input uses the header saved by eth_remove_hdr. Native drivers submit
 * the whole Ethernet II frame, excluding FCS. Both paths are IRQ-safe. */
short _cdecl if_input(struct netif *nif, BUF *buf, long delay, short type);
LONG ptos_xif_input_frame(struct netif *nif, BUF *buf);
ULONG ptos_xif_id(const struct netif *nif);
/* May be called from a driver IRQ. A new interface starts with no carrier. */
BOOL ptos_xif_set_carrier(const struct netif *nif, BOOL carrier);

#endif
