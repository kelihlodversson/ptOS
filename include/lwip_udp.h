/* Kernel staging contract for the isolated UDP engine. */
#ifndef PTOS_LWIP_UDP_H
#define PTOS_LWIP_UDP_H

#include "portab.h"

#define LWIP_UDP_PAYLOAD 1200

typedef struct lwip_udp LWIP_UDP_SOCKET;
typedef struct {
    UWORD port;
    UBYTE address[16];
} LWIP_UDP_NAME;

typedef struct {
    LWIP_UDP_NAME source;
    UWORD length;
    UBYTE data[LWIP_UDP_PAYLOAD];
} LWIP_UDP_RECORD;

LONG lwip_udp_open(ULONG family, LWIP_UDP_SOCKET **udp);
void lwip_udp_close(LWIP_UDP_SOCKET *udp);
LONG lwip_udp_bind(LWIP_UDP_SOCKET *udp, const LWIP_UDP_NAME *name);
LONG lwip_udp_connect(LWIP_UDP_SOCKET *udp, const LWIP_UDP_NAME *name);
LONG lwip_udp_name(LWIP_UDP_SOCKET *udp, BOOL peer, LWIP_UDP_NAME *name);
LONG lwip_udp_send(LWIP_UDP_SOCKET *udp, const LWIP_UDP_NAME *name, const void *payload, ULONG length);
/* Caller holds the XFS description and does not yield with a record borrowed. */
const LWIP_UDP_RECORD *lwip_udp_peek(const LWIP_UDP_SOCKET *udp);
void lwip_udp_pop(LWIP_UDP_SOCKET *udp);
void lwip_udp_retire(void); /* Worker context. */

#endif
