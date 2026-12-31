#ifndef PTOS_LWIP_XIF_H
#define PTOS_LWIP_XIF_H

#include "ip_interface_abi.h"

struct netif;

/* Private lwIP view. Call only on the network worker. */
struct netif *lwip_xif_attach(ULONG id);
#if CONF_WITH_NATIVE_IP
struct netif *lwip_xif_scope_netif(ULONG id);
ULONG lwip_xif_scope_id(unsigned zone);
#endif
LONG lwip_xif_configure(UWORD command, PTOS_IP_IF_CONFIG *config);
BOOL lwip_xif_run(void);
void lwip_xif_probe(void);

#endif
