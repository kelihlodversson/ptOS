/* Versioned native XFS IP interface controls. GPL version 2 or later. */
#ifndef PTOS_IP_INTERFACE_ABI_H
#define PTOS_IP_INTERFACE_ABI_H

#include "socket_abi.h"

#define PTOS_IP_IF_GET  0x4950
#define PTOS_IP_IF_SET  0x4951
#define PTOS_IP_IF_NEXT 0x4952
#define PTOS_IP_IF_STATS 0x4953
#define PTOS_IP_DHCP4_SOCKET 0x4954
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

/* Shared XIF software counters. The classic and native views use the
 * same counter widths and order. Hardware collisions are not reported. */
typedef struct {
    ULONG in_packets, in_errors, out_packets, out_errors, collisions;
} PTOS_IF_COUNTERS;

typedef struct {
    UWORD version, size;
    ULONG id;
    PTOS_IF_COUNTERS counters;
} PTOS_IP_IF_STATS_REQUEST;

/* On an unused AF_INET datagram socket, bind client port 68 to this XIF.
 * Repeat on the same socket and XIF to select the source address and obtain
 * a fresh transaction ID. Only UDP server port 67 is reachable. */
#define PTOS_DHCP4_CONFIGURED 0x01U /* Source is the interface's current IPv4 address. */
#define PTOS_DHCP4_CLIENT_PORT 68
#define PTOS_DHCP4_SERVER_PORT 67
typedef struct {
    UWORD version, size;
    ULONG id, flags, xid;
} PTOS_DHCP4_SOCKET;

_Static_assert(sizeof(PTOS_IP_IF_STATS_REQUEST) == 28, "IP interface statistics ABI size");
_Static_assert(offsetof(PTOS_IP_IF_STATS_REQUEST, counters) == 8, "IP interface statistics offset");
_Static_assert(sizeof(PTOS_DHCP4_SOCKET) == 16, "DHCPv4 socket control ABI size");

/* FreeMiNT sys/mint/sockio.h and sys/sockets/inet4/if.h. */
#define GEMDOS_SIOCGIFFLAGS   0x530d
#define GEMDOS_SIOCSIFFLAGS   0x530e
#define GEMDOS_SIOCGIFADDR    0x530f
#define GEMDOS_SIOCSIFADDR    0x5310
#define GEMDOS_SIOCGIFBRDADDR 0x5313
#define GEMDOS_SIOCGIFNETMASK 0x5315
#define GEMDOS_SIOCSIFNETMASK 0x5316
#define GEMDOS_SIOCGIFMTU     0x531b
#define GEMDOS_SIOCGIFSTATS   0x531d
#define GEMDOS_SIOCGIFHWADDR  0x5332

#define PTOS_MINT_IFF_UP        0x0001U
#define PTOS_MINT_IFF_BROADCAST 0x0002U
#define PTOS_MINT_IFF_RUNNING   0x0040U
#define PTOS_MINT_AF_LINK      200

typedef struct {
    char name[16];
    union {
        PTOS_SOCKADDR_IN ipv4;
        struct {
            UWORD family, type, length;
            UBYTE address[8];
        } link;
        UWORD flags;
        LONG mtu;
        PTOS_IF_COUNTERS statistics;
    } value;
} PTOS_MINT_IFREQ;

_Static_assert(sizeof(PTOS_MINT_IFREQ) == 36, "FreeMiNT ifreq ABI size");
_Static_assert(offsetof(PTOS_MINT_IFREQ, value) == 16, "FreeMiNT ifreq value offset");

#endif
