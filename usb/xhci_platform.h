/*
 * xhci_platform.h - platform resources for the shared xHCI driver
 * GPL version 2 or later.
 */

#ifndef XHCI_PLATFORM_H
#define XHCI_PLATFORM_H

#include "pci.h"

typedef struct {
    volatile UBYTE *mmio;
    UQUAD length;
    PCI_HANDLE pci;
    UWORD pci_command;
} xhci_platform_t;

BOOL xhci_platform_probe(xhci_platform_t *platform);
BOOL xhci_platform_dma(const void *buffer, ULONG size, UQUAD *address);

#endif
