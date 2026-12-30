#ifndef PTOS_LWIP_XIF_H
#define PTOS_LWIP_XIF_H

#include "portab.h"

struct netif;

/* Private lwIP view. Call only on the network worker. */
struct netif *lwip_xif_attach(ULONG id);
BOOL lwip_xif_run(void);
void lwip_xif_probe(void);

#endif
