#ifndef PTOS_LWIP_XIF_H
#define PTOS_LWIP_XIF_H

#include "ip_interface_abi.h"

struct netif;

/* Private lwIP view. Call only on the network worker. */
struct netif *lwip_xif_attach(ULONG id);
LONG lwip_xif_configure(UWORD command, PTOS_IP_IF_CONFIG *config);
BOOL lwip_xif_run(void);
void lwip_xif_probe(void);

#endif
