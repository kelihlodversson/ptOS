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
#define PTOS_XIF_ETH_HEADER_SIZE 14
#define PTOS_XIF_ETH_MTU_MAX 1500
#define PTOS_XIF_BUF_COUNT 16
#define PTOS_XIF_BUF_CAPACITY 1600
#define HWTYPE_ETH 1
#define PKTYPE_IP 0x0800
#define PKTYPE_ARP 0x0806
#define PKTYPE_RARP 0x8035
#define PKTYPE_IPV6 0x86dd

#define BUF_NORMAL 0
#define BUF_ATOMIC 1
#define BUF_RESERVE_START 1
#define BUF_RESERVE_END 2
#define BUF_LEAD_SPACE(b) ((b)->dstart - (b)->data)
#define BUF_TRAIL_SPACE(b) ((long)((b)->buflen - sizeof(BUF)) - ((b)->dend - (b)->data))
#define IF_PRIORITIES 2

typedef struct buf BUF;
struct ifq;

struct buf {
    unsigned long buflen;
    char *dstart, *dend;
    BUF *next, *prev, *link3;
    short links;
    long info;
    BOOL ethernet_stripped;
    UBYTE ethernet_header[PTOS_XIF_ETH_HEADER_SIZE];
    struct ifq *queue;
    char data[0];
};

struct ifq {
    short maxqlen, qlen, curr;
    BUF *qfirst[IF_PRIORITIES];
    BUF *qlast[IF_PRIORITIES];
};

/* Both modes draw from the same bounded pool. size includes headroom. */
BUF *_cdecl buf_alloc(unsigned long size, unsigned long reserve, short mode);
/* Clone copies payload/metadata, returning a distinct reference. */
BUF *_cdecl buf_clone(BUF *buf, short mode);
/* Success returns the caller's reference, possibly to a replacement. A
 * failed reservation leaves that reference and its data intact. */
BUF *_cdecl buf_reserve(BUF *buf, long reserve, short end);
void _cdecl buf_ref(BUF *buf);
void _cdecl buf_deref(BUF *buf, short mode);
void _cdecl buf_free(BUF *buf, short mode);

/* Enqueue consumes one reference on success or error. Dequeue returns the
 * queue's reference. An intrusive BUF can belong to at most one queue. */
short _cdecl if_enqueue(struct ifq *queue, BUF *buf, short priority);
BUF *_cdecl if_dequeue(struct ifq *queue);
void _cdecl if_flushq(struct ifq *queue);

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

/* Build consumes the caller's reference on failure. Remove advances dstart
 * and saves the full header for if_input. A zero return leaves BUF unchanged. */
BUF *_cdecl eth_build_hdr(BUF *buf, struct netif *nif, const char *destination, short type);
short _cdecl eth_remove_hdr(BUF *buf);
/* Both receive entry points consume a submitted BUF on success or error.
 * if_input uses the header saved by eth_remove_hdr. Native drivers submit
 * the whole Ethernet II frame, excluding FCS. Both paths are IRQ-safe. */
short _cdecl if_input(struct netif *nif, BUF *buf, long delay, short type);
LONG ptos_xif_input_frame(struct netif *nif, BUF *buf);
/* Transfer a queued frame to the caller, addressed by the active XIF ID. */
BUF *ptos_xif_recv(ULONG id);

ULONG ptos_xif_id(const struct netif *nif);
BOOL ptos_xif_get(ULONG id, struct ptos_xif_info *info);
/* Copy the interface with the lowest ID greater than after. Start at zero. */
BOOL ptos_xif_next(ULONG after, struct ptos_xif_info *info);
/* May be called from a driver IRQ. A new interface starts with no carrier. */
BOOL ptos_xif_set_carrier(const struct netif *nif, BOOL carrier);

#endif
