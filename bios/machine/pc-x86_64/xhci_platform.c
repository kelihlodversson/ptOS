/*
 * xhci_platform.c - PC resources for the shared xHCI driver
 * GPL version 2 or later.
 */

#include "emutos.h"
#include "pgtable.h"
#include "../../../usb/xhci_platform.h"

#define XHCI_PCI_CLASS 0x0c0330UL

BOOL xhci_platform_probe(xhci_platform_t *platform)
{
    pci_resource_t bar;
    PCI_HANDLE handle;
    UWORD command;
    volatile UBYTE *mmio;

    if (pci_find_classcode(XHCI_PCI_CLASS, 0, 0, &handle) != PCI_SUCCESSFUL ||
        pci_get_resource(handle, 0, &bar) != PCI_SUCCESSFUL ||
        (bar.flags & PCI_RESOURCE_IO) ||
        pci_read_config_word(handle, PCI_CONFIG_COMMAND, &command) != PCI_SUCCESSFUL)
        return FALSE;

    mmio = x86_64_map_boot_mmio(bar.start, bar.length);
    if (!mmio)
        return FALSE;

    /* Allow MMIO while the common core requests ownership from firmware.
     * Bus mastering is enabled there only after reset and DMA validation. */
    if (pci_write_config_word(handle, PCI_CONFIG_COMMAND,
                              command | PCI_COMMAND_MEMORY) != PCI_SUCCESSFUL)
        return FALSE;

    platform->mmio = mmio;
    platform->length = bar.length;
    platform->pci = handle;
    platform->pci_command = command;
    return TRUE;
}

BOOL xhci_platform_dma(const void *buffer, ULONG size, UQUAD *address)
{
    /* The PC PCI host addresses RAM directly. The image is contiguous. */
    return x86_64_kernel_image_phys(buffer, size, address);
}
