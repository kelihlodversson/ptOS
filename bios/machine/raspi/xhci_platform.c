/*
 * xhci_platform.c - Raspberry Pi 4 resources for the shared xHCI driver
 * GPL version 2 or later.
 */

#include "emutos.h"
#include "raspi_io.h"
#include "raspi_pci.h"
#include "raspi_vl805.h"
#include "../../../usb/xhci_platform.h"

BOOL xhci_platform_probe(xhci_platform_t *platform)
{
    raspi_vl805_resources_t resources;

    if (!raspi_vl805_get_resources(&resources) ||
        pci_read_config_word(resources.pci, PCI_CONFIG_COMMAND,
                             &platform->pci_command) != PCI_SUCCESSFUL)
        return FALSE;

    platform->mmio = (volatile UBYTE *)(uintptr_t)resources.mmio_base;
    platform->length = resources.mmio_size;
    platform->pci = resources.pci;
    return TRUE;
}

BOOL xhci_platform_dma(const void *buffer, ULONG size, UQUAD *address)
{
    ULONG phys = virt_to_phys(buffer);

    /* The BCM2711 inbound PCIe window maps SDRAM at bus address zero.
     * The VideoCore alias used by the DWC2 USB controller is unrelated. */
    if (!size || size - 1 > UINT32_MAX - phys ||
        virt_to_phys((const UBYTE *)buffer + size - 1) != phys + size - 1)
        return FALSE;
    return raspi_pci_dma_address(phys, size, address);
}
