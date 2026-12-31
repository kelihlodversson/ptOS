/* Bounded local packet delivery on the lwIP worker. GPL version 2 or later. */
#ifndef PTOS_LWIP_LOCAL_H
#define PTOS_LWIP_LOCAL_H

#include "lwip/err.h"
#include "lwip/ip_addr.h"
#include "portab.h"

struct pbuf;

/* Zero targets private loopback. Other IDs are resolved again at delivery. */
err_t lwip_local_enqueue(struct pbuf *packet, ULONG interface_id);
#if CONF_WITH_NATIVE_IP
ULONG lwip_xif_local_id4(const ip4_addr_t *address);
ULONG lwip_xif_local_id6(const ip6_addr_t *address);
struct netif *lwip_xif_local_route4(const ip4_addr_t *source, const ip4_addr_t *destination);
struct netif *lwip_xif_local_route6(const ip6_addr_t *source, const ip6_addr_t *destination);
void lwip_xif_local_input(ULONG id, struct pbuf *packet);
#endif

#endif
