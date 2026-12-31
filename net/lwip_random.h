/* Transport randomness on the serialized lwIP worker. GPL version 2 or later. */
#ifndef PTOS_LWIP_RANDOM_H
#define PTOS_LWIP_RANDOM_H

#include "lwip/tcp.h"
#include "lwip/udp.h"

u32_t ptos_lwip_tcp_isn(const ip_addr_t *local, u16_t local_port,
                       const ip_addr_t *remote, u16_t remote_port);
err_t lwip_tcp_bind_port(struct tcp_pcb *pcb, const ip_addr_t *ip, u16_t port);
err_t lwip_udp_bind_port(struct udp_pcb *pcb, const ip_addr_t *ip, u16_t port);
int ptos_lwip_ip6_input(struct pbuf *packet, struct netif *input);

#if CONF_WITH_LWIP_LOOPBACK_TEST
void lwip_random_probe(void);
#else
void lwip_random_forget_isn(void);
int ptos_lwip_ip4_input(struct pbuf *packet, struct netif *input);
struct netif *ptos_lwip_ip4_route(const ip4_addr_t *source, const ip4_addr_t *destination);
struct netif *ptos_lwip_ip6_route(const ip6_addr_t *source, const ip6_addr_t *destination);
#endif

#endif
