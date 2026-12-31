/* FreeMiNT dummy Ethernet in the native XIF qualification profile. */
#ifndef PTOS_XIF_DUMMYETH_H
#define PTOS_XIF_DUMMYETH_H

#include "portab.h"

#define XIF_DUMMYETH_QUEUE_LIMIT 4

/* Called by the scheduler root. The device has no IRQ or DMA ownership. */
ULONG xif_dummyeth_start(void);
BOOL xif_dummyeth_stop(void);

#endif
