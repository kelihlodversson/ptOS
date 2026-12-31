#ifndef PTOS_LWIP_XIF_H
#define PTOS_LWIP_XIF_H

#include "ip_interface_abi.h"
#include "lwip/err.h"

struct netif;
struct pbuf;

/* Private lwIP view. Call only on the network worker. */
struct netif *lwip_xif_attach(ULONG id);
LONG lwip_xif_configure(UWORD command, PTOS_IP_IF_CONFIG *config);
BOOL lwip_xif_run(void);
/* Zero targets the private loopback. Other IDs are resolved again at delivery. */
err_t lwip_local_enqueue(struct pbuf *packet, ULONG interface_id);
#if CONF_WITH_NATIVE_IP
void lwip_xif_local_input(ULONG id, struct pbuf *packet);
#endif
void lwip_xif_probe(void);

#endif
