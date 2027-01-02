/*
 * pc_pci_irq.h - legacy level-triggered PCI IRQ dispatch
 * GPL version 2 or later.
 */
#ifndef PC_PCI_IRQ_H
#define PC_PCI_IRQ_H

#include "pci.h"

LONG pc_pci_irq_register(PCI_HANDLE handle, UBYTE line, pci_interrupt_handler_t handler, void *param);
LONG pc_pci_irq_unregister(PCI_HANDLE handle);

#endif
