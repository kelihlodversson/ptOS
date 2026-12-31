/* Versioned native XFS IP interface controls. GPL version 2 or later. */
#ifndef PTOS_IP_INTERFACE_ABI_H
#define PTOS_IP_INTERFACE_ABI_H

#include "portab.h"

#define PTOS_IP_IF_GET  0x4950
#define PTOS_IP_IF_SET  0x4951
#define PTOS_IP_IF_NEXT 0x4952
#define PTOS_IP_IF_VERSION 1

#define PTOS_IP_IF_UP       0x01U
#define PTOS_IP_IF_DEFAULT  0x02U
#define PTOS_IP_IF_CARRIER  0x04U  /* Read only. */
#define PTOS_IP_IF_IPV6_READY 0x08U /* Read only. */

/* Scalars use native order. IP addresses and masks use network byte order.
 * NEXT uses id as an exclusive cursor. MTU, unit, name and link_local are
 * output fields. A zero address removes the corresponding static address. */
typedef struct {
    UWORD version, size;
    ULONG id, flags;
    UWORD mtu;
    WORD unit;
    char name[16];
    UBYTE ipv4[4], mask[4], gateway[4];
    UBYTE ipv6[16], link_local[16];
} PTOS_IP_IF_CONFIG;

_Static_assert(sizeof(PTOS_IP_IF_CONFIG) == 76, "IP interface control ABI size");
_Static_assert(offsetof(PTOS_IP_IF_CONFIG, ipv4) == 32, "IP interface IPv4 offset");
_Static_assert(offsetof(PTOS_IP_IF_CONFIG, ipv6) == 44, "IP interface IPv6 offset");

#endif
