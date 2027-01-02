/* Kernel staging contract for the isolated UDP engine. */
#ifndef PTOS_LWIP_UDP_H
#define PTOS_LWIP_UDP_H

#include "ip_socket_name.h"
#include "ip_socket_options.h"

#define LWIP_UDP_PAYLOAD 1200

typedef struct lwip_udp LWIP_UDP_SOCKET;

typedef struct {
    IP_SOCKET_NAME source;
    UWORD length;
    UBYTE data[LWIP_UDP_PAYLOAD];
} LWIP_UDP_RECORD;

LONG lwip_udp_open(ULONG family, LWIP_UDP_SOCKET **udp);
void lwip_udp_close(LWIP_UDP_SOCKET *udp);
LONG lwip_udp_bind(LWIP_UDP_SOCKET *udp, const IP_SOCKET_NAME *name);
LONG lwip_udp_connect(LWIP_UDP_SOCKET *udp, const IP_SOCKET_NAME *name);
const IP_SOCKET_OPTIONS *lwip_udp_options(const LWIP_UDP_SOCKET *udp);
LONG lwip_udp_set_option(LWIP_UDP_SOCKET *udp, IP_SOCKET_OPTION option, LONG value);
LONG lwip_udp_name(LWIP_UDP_SOCKET *udp, BOOL peer, IP_SOCKET_NAME *name);
LONG lwip_udp_send(LWIP_UDP_SOCKET *udp, const IP_SOCKET_NAME *name, const void *payload, ULONG length);
/* Caller holds the XFS description and does not yield with a record borrowed. */
BOOL lwip_udp_scope_lost(const LWIP_UDP_SOCKET *udp);
LONG lwip_udp_scope_error(const LWIP_UDP_SOCKET *udp);
void lwip_udp_clear_scope_error(LWIP_UDP_SOCKET *udp);
const LWIP_UDP_RECORD *lwip_udp_peek(const LWIP_UDP_SOCKET *udp);
void lwip_udp_pop(LWIP_UDP_SOCKET *udp);
void lwip_udp_retire(void); /* Worker context. */
#if CONF_WITH_NATIVE_IP
#include "ip_interface_abi.h"
LONG lwip_udp_dhcp4_socket(LWIP_UDP_SOCKET *udp, PTOS_DHCP4_SOCKET *request);
void lwip_udp_retire_scope(unsigned zone);
#endif

#endif
