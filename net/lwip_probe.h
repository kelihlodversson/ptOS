/* Private loopback test; all entry points run in the lwIP worker. */
#ifndef PTOS_LWIP_PROBE_H
#define PTOS_LWIP_PROBE_H

struct netif;

void lwip_probe_start(struct netif *loop, unsigned queue_limit);
BOOL lwip_probe_step(BOOL idled);

#endif
