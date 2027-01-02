/* Firmware-assigned PC PCI configuration space. GPL version 2 or later. */
#include "emutos.h"
#include "port_io.h"
#include "kowner.h"
#include "pci_backend.h"
#include "pc_pci_irq.h"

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

/*
 * The i440FX/PIIX3 uses firmware-programmed PIRQ routes into the 8259 PIC.
 * Require that bridge and a matching programmed route. Other chipsets
 * need their platform interrupt routing before using this interface.
 */
static LONG pc_pci_hook_interrupt(PCI_HANDLE handle, UBYTE line,
                                  pci_interrupt_handler_t handler, void *param)
{
    PCI_HANDLE host, router;
    UBYTE bus, slot, pin, route;
    UWORD reg;

    if (pci_find_device(0x8086U, 0x1237U, 0, &host) != PCI_SUCCESSFUL ||
        pci_find_device(0x8086U, 0x7000U, 0, &router) != PCI_SUCCESSFUL ||
        pci_get_location(handle, &bus, &slot, NULL) != PCI_SUCCESSFUL || bus || !slot ||
        pci_read_config_byte(handle, PCI_CONFIG_INTERRUPT_PIN, &pin) != PCI_SUCCESSFUL ||
        pin < 1 || pin > 4)
        return PCI_FUNC_NOT_SUPPORTED;

    /* For the standard i440FX slot wiring, device 1 INTA# maps to PIRQA. */
    reg = 0x60 + ((slot + pin - 2U) & 3U);
    if (pci_read_config_byte(router, reg, &route) != PCI_SUCCESSFUL || route != line)
        return PCI_FUNC_NOT_SUPPORTED;
    return pc_pci_irq_register(handle, line, handler, param);
}

static LONG pc_pci_unhook_interrupt(PCI_HANDLE handle, UBYTE line)
{
    (void)line;
    return pc_pci_irq_unregister(handle);
}

static const pci_backend_t pc_pci_backend = {
    .init = pc_pci_init,
    .read_config = pc_pci_read,
    .write_config = pc_pci_write,
    .hook_interrupt = pc_pci_hook_interrupt,
    .unhook_interrupt = pc_pci_unhook_interrupt,
    .firmware_assigned = TRUE,
};

const pci_backend_t *pci_backend_get(void)
{
    return &pc_pci_backend;
}
