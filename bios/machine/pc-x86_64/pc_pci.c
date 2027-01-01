/* Firmware-assigned PC PCI configuration space. GPL version 2 or later. */
#include "emutos.h"
#include "port_io.h"
#include "kowner.h"
#include "pci_backend.h"

#if !CONF_WITH_PCI_PC
#error This file requires the PC PCI backend
#endif

#define PCI_CONF_ADDRESS 0xcf8
#define PCI_CONF_DATA 0xcfc
#define PCI_CONF_ENABLE 0x80000000UL

static LONG pc_pci_init(void)
{
    uintptr_t irq = kowner_irq_save();
    ULONG previous = port_inl(PCI_CONF_ADDRESS);
    BOOL present;

    port_outl(PCI_CONF_ADDRESS, PCI_CONF_ENABLE);
    present = port_inl(PCI_CONF_ADDRESS) == PCI_CONF_ENABLE;
    port_outl(PCI_CONF_ADDRESS, previous);
    kowner_irq_restore(irq);
    return present ? PCI_SUCCESSFUL : PCI_FUNC_NOT_SUPPORTED;
}

static ULONG pc_pci_address(UBYTE bus, UBYTE dev, UBYTE func, UWORD reg)
{
    return PCI_CONF_ENABLE | ((ULONG)bus << 16) | ((ULONG)dev << 11) |
           ((ULONG)func << 8) | (reg & 0xfcU);
}

static LONG pc_pci_read(UBYTE bus, UBYTE dev, UBYTE func, UWORD reg, UWORD size, ULONG *value)
{
    uintptr_t irq = kowner_irq_save();
    UWORD port = PCI_CONF_DATA + (reg & 3U);
    LONG result = PCI_SUCCESSFUL;

    port_outl(PCI_CONF_ADDRESS, pc_pci_address(bus, dev, func, reg));
    switch (size) {
    case 1: *value = port_inb(port); break;
    case 2: *value = port_inw(port); break;
    case 4: *value = port_inl(port); break;
    default: result = PCI_BAD_REGISTER_NUMBER; break;
    }
    kowner_irq_restore(irq);
    return result;
}

static LONG pc_pci_write(UBYTE bus, UBYTE dev, UBYTE func, UWORD reg, UWORD size, ULONG value)
{
    uintptr_t irq = kowner_irq_save();
    UWORD port = PCI_CONF_DATA + (reg & 3U);
    LONG result = PCI_SUCCESSFUL;

    port_outl(PCI_CONF_ADDRESS, pc_pci_address(bus, dev, func, reg));
    switch (size) {
    case 1: port_outb(port, value); break;
    case 2: port_outw(port, value); break;
    case 4: port_outl(port, value); break;
    default: result = PCI_BAD_REGISTER_NUMBER; break;
    }
    kowner_irq_restore(irq);
    return result;
}

static const pci_backend_t pc_pci_backend = {
    .init = pc_pci_init,
    .read_config = pc_pci_read,
    .write_config = pc_pci_write,
    /* The PIC input number cannot be inferred from a firmware PCI line. */
    .firmware_assigned = TRUE,
};

const pci_backend_t *pci_backend_get(void)
{
    return &pc_pci_backend;
}
