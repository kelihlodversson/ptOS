/* FreeMiNT GEMDOS socket calls and family-independent argument layouts. */
#ifndef PTOS_SOCKET_ABI_H
#define PTOS_SOCKET_ABI_H

#include "portab.h"

#define GEMDOS_FSOCKET      0x160
#define GEMDOS_FSOCKETPAIR  0x161
#define GEMDOS_FACCEPT      0x162
#define GEMDOS_FCONNECT     0x163
#define GEMDOS_FBIND        0x164
#define GEMDOS_FLISTEN      0x165
#define GEMDOS_FRECVMSG     0x166
#define GEMDOS_FSENDMSG     0x167
#define GEMDOS_FRECVFROM    0x168
#define GEMDOS_FSENDTO      0x169
#define GEMDOS_FSETSOCKOPT  0x16a
#define GEMDOS_FGETSOCKOPT  0x16b
#define GEMDOS_FGETPEERNAME 0x16c
#define GEMDOS_FGETSOCKNAME 0x16d
#define GEMDOS_FSHUTDOWN    0x16e

/* Call after normalizing to the original socket opcode. */
static inline unsigned gemdos_socket_arg_count(unsigned fn)
{
    switch (fn) {
    case GEMDOS_FSOCKETPAIR: return 4;
    case GEMDOS_FRECVFROM: case GEMDOS_FSENDTO: return 6;
    case GEMDOS_FSETSOCKOPT: case GEMDOS_FGETSOCKOPT: return 5;
    case GEMDOS_FLISTEN: case GEMDOS_FSHUTDOWN: return 2;
    default: return 3;
    }
}

#define PTOS_SOCKET_IOV_MAX 1024
#define PTOS_AF_INET 2
#define PTOS_AF_INET6 10
#define PTOS_SOCK_DGRAM 2
#define PTOS_IPPROTO_TCP 6
#define PTOS_IPPROTO_UDP 17
#define PTOS_IPPROTO_IPV6 41
#define PTOS_TCP_NODELAY 1
#define PTOS_IPV6_V6ONLY 26

/* Family and scope are native-endian. Port, address and flowinfo are
 * network-order bytes, irrespective of the kernel's integer byte order. */
typedef struct {
    UWORD family;
    UBYTE port[2], address[4], padding[8];
} PTOS_SOCKADDR_IN;

typedef struct {
    UWORD family;
    UBYTE port[2], flowinfo[4], address[16];
    ULONG scope;
} PTOS_SOCKADDR_IN6;

_Static_assert(sizeof(PTOS_SOCKADDR_IN) == 16, "IPv4 socket ABI size");
_Static_assert(sizeof(PTOS_SOCKADDR_IN6) == 28, "IPv6 socket ABI size");

/* The user ABIs are ILP32, in the caller's byte order. The x86 kernel
 * itself is LP64, so it uses 32-bit addresses even for pointer fields. */
typedef struct {
    ULONG base;
    LONG len;
} PTOS_SOCKET_IOV;

typedef struct {
    ULONG name;
    LONG namelen;
    ULONG iov;
    LONG iovlen;
    ULONG rights;
    LONG rightslen;
} PTOS_SOCKET_MSG;

#endif
