/* Internal modern virtio transport operations. GPL version 2 or later. */
#ifndef PTOS_VIRTIO_TRANSPORT_H
#define PTOS_VIRTIO_TRANSPORT_H

#include "virtio.h"

#define VIRTIO_STATUS_ACKNOWLEDGE  0x01U
#define VIRTIO_STATUS_DRIVER       0x02U
#define VIRTIO_STATUS_DRIVER_OK    0x04U
#define VIRTIO_STATUS_FEATURES_OK  0x08U
#define VIRTIO_STATUS_NEEDS_RESET  0x40U
#define VIRTIO_STATUS_FAILED       0x80U
#define VIRTIO_READY_STATUS (VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK)

typedef struct {
    UQUAD desc, avail, used;
} VIRTIO_RING_ADDRESSES;

struct virtio_transport {
    UBYTE (*read_status)(const VIRTIO_DEV *dev);
    BOOL (*write_status)(VIRTIO_DEV *dev, UBYTE status);
    BOOL (*read_features)(const VIRTIO_DEV *dev, UWORD word, ULONG *features);
    BOOL (*write_features)(VIRTIO_DEV *dev, UWORD word, ULONG features);
    BOOL (*read_generation)(const VIRTIO_DEV *dev, ULONG *generation);
    BOOL (*read_config)(const VIRTIO_DEV *dev, ULONG offset, UWORD width, ULONG *value);
    BOOL (*prepare_queue)(VIRTIO_DEV *dev, VIRTIO_QUEUE *queue, const VIRTIO_RING_ADDRESSES *address);
    BOOL (*enable_queue)(VIRTIO_DEV *dev);
    BOOL (*finish_reset)(VIRTIO_DEV *dev);
    BOOL (*dma_address)(const VIRTIO_DEV *dev, const void *buf, ULONG length, UQUAD *address);
    BOOL (*notify)(VIRTIO_QUEUE *queue);
    void (*ack_interrupt)(VIRTIO_DEV *dev);
};

BOOL virtio_negotiate(VIRTIO_DEV *dev, ULONG required, ULONG optional);
#if CONF_WITH_VIRTIO
BOOL virtio_mmio_open(UWORD type, UWORD index, ULONG required, ULONG optional, VIRTIO_DEV *dev);
#endif

#endif
