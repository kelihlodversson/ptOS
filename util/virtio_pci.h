/* Modern virtio PCI configuration discovery. GPL version 2 or later. */
#ifndef PTOS_VIRTIO_PCI_H
#define PTOS_VIRTIO_PCI_H

#include "pci.h"

typedef struct {
    UQUAD base;
    ULONG offset, length;
    UBYTE bar;
} VIRTIO_PCI_REGION;

typedef struct {
    PCI_HANDLE handle;
    VIRTIO_PCI_REGION common, notify, isr, device;
    ULONG notify_multiplier;
    UBYTE config_cap;
} VIRTIO_PCI_DEVICE;

LONG virtio_pci_find(UWORD type, UWORD index, VIRTIO_PCI_DEVICE *device);
LONG virtio_pci_read_common_word(const VIRTIO_PCI_DEVICE *device, ULONG offset, UWORD *value);

struct virtio_dev;
BOOL virtio_pci_open(UWORD type, UWORD index, ULONG required, ULONG optional, struct virtio_dev *dev);

#endif
