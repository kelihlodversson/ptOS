/* Native virtio Ethernet interface. GPL version 2 or later. */
#ifndef PTOS_VIRTIO_NET_H
#define PTOS_VIRTIO_NET_H

#include "portab.h"

/* The scheduler root owns start, poll, stop and the XIF output callbacks. */
ULONG virtio_net_start(UWORD index);
BOOL virtio_net_poll(void);
unsigned virtio_net_start_all(void);
BOOL virtio_net_stop_all(void);
BOOL virtio_net_stop(UWORD index);
void virtio_net_probe(void);

#endif
