/*
 * pci_core.c - native pTOS PCI access layer
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */

/* #define ENABLE_KDEBUG */

#include "config.h"

#if CONF_WITH_PCI

#include "pci.h"
#include "pci_backend.h"
#include "endian.h"
#include "kprint.h"
#include "string.h"

#define PCI_MAX_DEVICES 64
#define PCI_AUTO_BUS_LIMIT 8U
#define PCI_BUS_NUMBERS 256U
#define PCI_DEVICES_PER_BUS 32
#define PCI_FUNCTIONS_PER_DEVICE 8
#define PCI_HEADER_MULTIFUNCTION 0x80U
#define PCI_HEADER_TYPE_MASK     0x7fU
#define PCI_HEADER_TYPE_DEVICE   0x00U
#define PCI_HEADER_TYPE_BRIDGE   0x01U
#define PCI_CLASS_BRIDGE_PCI 0x060400UL
#define PCI_BRIDGE_BARS          2
#define PCI_BAR_IO              0x00000001UL
#define PCI_BAR_MEM_TYPE_MASK   0x00000006UL
#define PCI_BAR_MEM_TYPE_64     0x00000004UL
#define PCI_BAR_MEM_TYPE_1M     0x00000002UL
#define PCI_BAR_IO_MASK         0xfffffffcUL
#define PCI_BAR_MEM_MASK        0xfffffff0UL

typedef struct {
    PCI_HANDLE handle;
    UBYTE bus;
    UBYTE dev;
    UBYTE func;
    UWORD vendor;
    UWORD device;
    ULONG classcode;
    UBYTE header_type;
    UBYTE interrupt_line;
    UBYTE interrupt_pin;
    pci_resource_t resources[PCI_MAX_BARS];
    pci_card_callback_t callback;
    LONG used;
} pci_device_t;

static const pci_backend_t *pci_backend;
static pci_device_t pci_devices[PCI_MAX_DEVICES];
static UWORD pci_device_count;
static UBYTE pci_bus_scanned[PCI_BUS_NUMBERS / 8U];
static UBYTE pci_next_bus;
static BOOL pci_table_full_reported;

static pci_device_t *pci_device_from_handle(PCI_HANDLE handle);
static LONG pci_check_reg(UWORD reg, UWORD size);
static LONG pci_read_config_raw(pci_device_t *device, UWORD reg, UWORD size, ULONG *value);
static LONG pci_write_config_raw(pci_device_t *device, UWORD reg, UWORD size, ULONG value);
static void pci_scan_bus(UBYTE bus);
static void pci_scan_device(UBYTE bus, UBYTE dev);
static pci_device_t *pci_add_function(UBYTE bus, UBYTE dev, UBYTE func);
static void pci_scan_bridge(pci_device_t *device);
static BOOL pci_is_pci_bridge(const pci_device_t *device);
static void pci_decode_bars(pci_device_t *device);
static void pci_decode_bar(pci_device_t *device, UWORD bar, ULONG low, BOOL wide);
static UWORD pci_bar_limit(const pci_device_t *device);
static BOOL pci_class_matches(ULONG device_class, ULONG requested_class, ULONG requested_mask);
static void pci_self_check(void);
static void pci_dummy_interrupt(void *param);
static LONG pci_find_resource_for_address(pci_device_t *device, BOOL io, ULONG address, UWORD size, pci_resource_t **resource);
static LONG pci_read_bus_byte(PCI_HANDLE handle, ULONG address, BOOL io, UBYTE *value);
static LONG pci_read_bus_word(PCI_HANDLE handle, ULONG address, BOOL io, UWORD *value);
static LONG pci_read_bus_long(PCI_HANDLE handle, ULONG address, BOOL io, ULONG *value);
static LONG pci_write_bus_byte(PCI_HANDLE handle, ULONG address, BOOL io, UBYTE value);
static LONG pci_write_bus_word(PCI_HANDLE handle, ULONG address, BOOL io, UWORD value);
static LONG pci_write_bus_long(PCI_HANDLE handle, ULONG address, BOOL io, ULONG value);

static pci_device_t *pci_device_from_handle(PCI_HANDLE handle)
{
    ULONG index;

    if (handle == PCI_HANDLE_NONE)
        return 0;

    index = handle - 1UL;
    if (index >= (ULONG)pci_device_count)
        return 0;

    if (pci_devices[index].handle != handle)
        return 0;

    return &pci_devices[index];
}

static LONG pci_check_reg(UWORD reg, UWORD size)
{
    if (reg >= 256U)
        return PCI_BAD_REGISTER_NUMBER;

    if ((ULONG)reg + (ULONG)size > 256UL)
        return PCI_BAD_REGISTER_NUMBER;

    if ((size == 2U) && ((reg & 1U) != 0U))
        return PCI_BAD_REGISTER_NUMBER;

    if ((size == 4U) && ((reg & 3U) != 0U))
        return PCI_BAD_REGISTER_NUMBER;

    if ((size != 1U) && (size != 2U) && (size != 4U))
        return PCI_BAD_REGISTER_NUMBER;

    return PCI_SUCCESSFUL;
}

static LONG pci_read_config_raw(pci_device_t *device, UWORD reg, UWORD size, ULONG *value)
{
    LONG ret;

    if ((device == 0) || (value == 0))
        return PCI_GENERAL_ERROR;

    ret = pci_check_reg(reg, size);
    if (ret != PCI_SUCCESSFUL)
        return ret;

    if ((pci_backend == 0) || (pci_backend->read_config == 0))
        return PCI_FUNC_NOT_SUPPORTED;

    return pci_backend->read_config(device->bus, device->dev, device->func, reg, size, value);
}

static LONG pci_write_config_raw(pci_device_t *device, UWORD reg, UWORD size, ULONG value)
{
    LONG ret;

    if (device == 0)
        return PCI_GENERAL_ERROR;

    ret = pci_check_reg(reg, size);
    if (ret != PCI_SUCCESSFUL)
        return ret;

    if ((pci_backend == 0) || (pci_backend->write_config == 0))
        return PCI_FUNC_NOT_SUPPORTED;

    return pci_backend->write_config(device->bus, device->dev, device->func, reg, size, value);
}

static void pci_scan_bus(UBYTE bus)
{
    UBYTE dev;
    UBYTE mask = 1U << (bus % 8U);
    UBYTE *scanned = &pci_bus_scanned[bus / 8U];

    KDEBUG(("pci: scan bus %u\n", bus));

    if (!pci_backend->firmware_assigned && bus >= PCI_AUTO_BUS_LIMIT)
        return;
    if (*scanned & mask)
        return;

    *scanned |= mask;
    for (dev = 0; dev < PCI_DEVICES_PER_BUS; dev++) {
        KDEBUG(("pci: probe %u:%u.0\n", bus, dev));
        pci_scan_device(bus, dev);
        KDEBUG(("pci: probe %u:%u.0 done\n", bus, dev));
    }

    KDEBUG(("pci: scan bus %u done\n", bus));
}

static void pci_scan_device(UBYTE bus, UBYTE dev)
{
    ULONG value;
    pci_device_t *device;
    UBYTE header_type;
    UBYTE func;

    if ((pci_backend == 0) || (pci_backend->read_config == 0))
        return;

    if (pci_backend->read_config(bus, dev, 0, PCI_CONFIG_VENDOR_ID, 2, &value) != PCI_SUCCESSFUL)
        return;

    if ((UWORD)value == PCI_ANY_VENDOR)
        return;

    device = pci_add_function(bus, dev, 0);
    if (device != 0)
        pci_scan_bridge(device);

    if (pci_backend->read_config(bus, dev, 0, PCI_CONFIG_HEADER_TYPE, 1, &value) != PCI_SUCCESSFUL)
        return;

    header_type = (UBYTE)value;
    if ((header_type & PCI_HEADER_MULTIFUNCTION) == 0U)
        return;

    for (func = 1; func < PCI_FUNCTIONS_PER_DEVICE; func++) {
        if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_VENDOR_ID, 2, &value) == PCI_SUCCESSFUL) {
            if ((UWORD)value != PCI_ANY_VENDOR) {
                device = pci_add_function(bus, dev, func);
                if (device != 0)
                    pci_scan_bridge(device);
            }
        }
    }
}

static BOOL pci_is_pci_bridge(const pci_device_t *device)
{
    if (device == 0)
        return FALSE;
    if ((device->header_type & PCI_HEADER_TYPE_MASK) != PCI_HEADER_TYPE_BRIDGE)
        return FALSE;
    return (device->classcode & PCI_CLASS_CODE_MASK) == PCI_CLASS_BRIDGE_PCI;
}

static void pci_scan_bridge(pci_device_t *device)
{
    ULONG value;
    UBYTE secondary;
    UBYTE subordinate;

    if (!pci_is_pci_bridge(device))
        return;

    if (pci_read_config_raw(device, PCI_CONFIG_SECONDARY_BUS, 1, &value) != PCI_SUCCESSFUL)
        return;
    secondary = (UBYTE)value;

    if (pci_read_config_raw(device, PCI_CONFIG_SUBORDINATE_BUS, 1, &value) != PCI_SUCCESSFUL)
        return;
    subordinate = (UBYTE)value;

    if ((secondary == 0U) || (subordinate < secondary)) {
        if (pci_backend->firmware_assigned || pci_next_bus >= PCI_AUTO_BUS_LIMIT)
            return;
        secondary = pci_next_bus++;
        subordinate = secondary;
        pci_write_config_raw(device, PCI_CONFIG_PRIMARY_BUS, 1, (ULONG)device->bus);
        pci_write_config_raw(device, PCI_CONFIG_SECONDARY_BUS, 1, (ULONG)secondary);
        pci_write_config_raw(device, PCI_CONFIG_SUBORDINATE_BUS, 1, (ULONG)subordinate);
    }

    pci_scan_bus(secondary);
}

static pci_device_t *pci_add_function(UBYTE bus, UBYTE dev, UBYTE func)
{
    ULONG value;
    ULONG base;
    ULONG subclass;
    ULONG progif;
    pci_device_t *device;

    KDEBUG(("pci: add %u:%u.%u\n", bus, dev, func));


    if (pci_device_count >= PCI_MAX_DEVICES) {
        if (!pci_table_full_reported) {
            KINFO(("pci: device table full\n"));
            pci_table_full_reported = TRUE;
        }
        return 0;
    }

    device = &pci_devices[pci_device_count];
    device->handle = (PCI_HANDLE)pci_device_count + 1UL;
    device->bus = bus;
    device->dev = dev;
    device->func = func;

    if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_VENDOR_ID, 2, &value) != PCI_SUCCESSFUL)
        return 0;
    device->vendor = (UWORD)value;

    if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_DEVICE_ID, 2, &value) != PCI_SUCCESSFUL)
        return 0;
    device->device = (UWORD)value;

    if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_BASE_CLASS, 1, &base) != PCI_SUCCESSFUL)
        return 0;
    if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_SUBCLASS, 1, &subclass) != PCI_SUCCESSFUL)
        return 0;
    if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_PROGIF, 1, &progif) != PCI_SUCCESSFUL)
        return 0;
    device->classcode = ((base & 0xffUL) << 16) | ((subclass & 0xffUL) << 8) | (progif & 0xffUL);

    if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_HEADER_TYPE, 1, &value) != PCI_SUCCESSFUL)
        return 0;
    device->header_type = (UBYTE)value;

    if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_INTERRUPT_LINE, 1, &value) != PCI_SUCCESSFUL)
        value = 0UL;
    device->interrupt_line = (UBYTE)value;

    if (pci_backend->read_config(bus, dev, func, PCI_CONFIG_INTERRUPT_PIN, 1, &value) != PCI_SUCCESSFUL)
        value = 0UL;
    device->interrupt_pin = (UBYTE)value;

    KDEBUG(("pci: %u:%u.%u class %06lx hdr %02x\n",
       bus, dev, func,
       (unsigned long)device->classcode,
       device->header_type));

    KDEBUG(("pci: decode BARs %u:%u.%u\n", bus, dev, func));

    pci_decode_bars(device);

    KDEBUG(("pci: BARs done %u:%u.%u\n", bus, dev, func));

    device->callback = 0;
    device->used = 0;
    pci_device_count++;
    return device;
}

static void pci_decode_bars(pci_device_t *device)
{
    UWORD bar;
    UWORD last = PCI_MAX_BARS;
    UWORD limit = pci_bar_limit(device);
    ULONG command = 0;
    BOOL restore_command = FALSE;

    if (!limit)
        return;

    /*
     * On a firmware-configured PC, size BARs before drivers claim the
     * device. Keep both decoders disabled until the original BARs are
     * back in place. Use a word write so PCI status bits are untouched.
     */
    if (pci_backend->firmware_assigned) {
        ULONG decode = PCI_COMMAND_IO | PCI_COMMAND_MEMORY;

        if (pci_read_config_raw(device, PCI_CONFIG_COMMAND, 2, &command) != PCI_SUCCESSFUL)
            return;
        if (command & decode) {
            if (pci_write_config_raw(device, PCI_CONFIG_COMMAND, 2, command & ~decode) != PCI_SUCCESSFUL)
                return;
            restore_command = TRUE;
        }
    }

    for (bar = 0; bar < limit; bar++) {
        ULONG low;
        BOOL wide;

        if (pci_read_config_raw(device, PCI_CONFIG_BAR0 + bar * 4U, 4, &low) != PCI_SUCCESSFUL)
            continue;
        wide = !(low & PCI_BAR_IO) && (low & PCI_BAR_MEM_TYPE_MASK) == PCI_BAR_MEM_TYPE_64;
        if (wide && bar + 1U == limit)
            break;
        pci_decode_bar(device, bar, low, wide);
        if (device->resources[bar].length)
            last = bar;
        if (wide)
            bar++;
    }

    if (restore_command)
        pci_write_config_raw(device, PCI_CONFIG_COMMAND, 2, command);
    if (last < PCI_MAX_BARS)
        device->resources[last].flags |= PCI_RESOURCE_LAST;
}

static UWORD pci_bar_limit(const pci_device_t *device)
{
    UBYTE type;

    type = device->header_type & PCI_HEADER_TYPE_MASK;
    if (type == PCI_HEADER_TYPE_DEVICE)
        return PCI_MAX_BARS;
    if (type == PCI_HEADER_TYPE_BRIDGE)
        return PCI_BRIDGE_BARS;
    return 0;
}

static void pci_decode_bar(pci_device_t *device, UWORD bar, ULONG low, BOOL wide)
{
    UWORD reg = PCI_CONFIG_BAR0 + bar * 4U;
    ULONG low_mask, high_mask = 0;
    ULONG high = 0;
    ULONG phys_address;
    BOOL io = (low & PCI_BAR_IO) != 0;
    ULONG address_mask = io ? PCI_BAR_IO_MASK : PCI_BAR_MEM_MASK;
    ULONG mem_type = low & PCI_BAR_MEM_TYPE_MASK;
    UQUAD address, size_mask, length;
    LONG result;
    pci_resource_t *resource;

    if (!low)
        return;
    if (wide && pci_read_config_raw(device, reg + 4U, 4, &high) != PCI_SUCCESSFUL)
        return;
    if (!io && mem_type == PCI_BAR_MEM_TYPE_MASK)
        return;
    if (!io && mem_type == PCI_BAR_MEM_TYPE_1M)
        address_mask &= 0xfffffUL;
    address = ((UQUAD)high << 32) | (low & address_mask);
    /* A non-PC backend may map a BAR at bus address zero. */
    if (!address && pci_backend->firmware_assigned)
        return;

    if (pci_write_config_raw(device, reg, 4, UINT32_MAX) != PCI_SUCCESSFUL)
        return;
    if (wide && pci_write_config_raw(device, reg + 4U, 4, UINT32_MAX) != PCI_SUCCESSFUL) {
        pci_write_config_raw(device, reg, 4, low);
        return;
    }
    result = pci_read_config_raw(device, reg, 4, &low_mask);
    if (wide) {
        if (result == PCI_SUCCESSFUL)
            result = pci_read_config_raw(device, reg + 4U, 4, &high_mask);
        pci_write_config_raw(device, reg + 4U, 4, high);
    }
    pci_write_config_raw(device, reg, 4, low);
    if (result != PCI_SUCCESSFUL)
        return;

    /* Some I/O BARs decode only the low 16 bits. */
    if (io && low_mask && !(low_mask & 0xffff0000UL))
        low_mask |= 0xffff0000UL;
    if (!io && mem_type == PCI_BAR_MEM_TYPE_1M)
        low_mask |= 0xfff00000UL;
    size_mask = ((UQUAD)high_mask << 32) | (low_mask & (io ? PCI_BAR_IO_MASK : PCI_BAR_MEM_MASK));
    if (!size_mask)
        return;
    length = wide ? -size_mask : (ULONG)(0UL - (ULONG)size_mask);
    if (!length || (length & (length - 1)) || (address & (length - 1)))
        return;

    resource = &device->resources[bar];
    if (pci_backend->bus_to_phys) {
        if (address > UINT32_MAX || length - 1 > UINT32_MAX - address ||
            pci_backend->bus_to_phys((ULONG)address, io, &phys_address) != PCI_SUCCESSFUL)
            return;
        resource->offset = phys_address - (ULONG)address;
    }
    resource->flags = PCI_RESOURCE_8BIT | PCI_RESOURCE_16BIT |
                      PCI_RESOURCE_32BIT | PCI_RESOURCE_ORDER_INTEL;
    if (io)
        resource->flags |= PCI_RESOURCE_IO;
    resource->start = address;
    resource->length = length;
}

LONG pci_init(void)
{
    LONG ret;
    UWORD bus, buses;

    pci_device_count = 0;
    pci_table_full_reported = FALSE;
    memset(pci_devices, 0, sizeof(pci_devices));
    memset(pci_bus_scanned, 0, sizeof(pci_bus_scanned));
    pci_next_bus = 1U;
    pci_backend = pci_backend_get();

    if ((pci_backend == 0) || (pci_backend->init == 0))
        return PCI_FUNC_NOT_SUPPORTED;

    ret = pci_backend->init();
    if (ret != PCI_SUCCESSFUL)
        return ret;

    /* A firmware-configured PC may have independent roots in segment 0. */
    buses = pci_backend->firmware_assigned ? PCI_BUS_NUMBERS : 1U;
    for (bus = 0; bus < buses; bus++)
        pci_scan_bus((UBYTE)bus);
    KINFO(("pci: %u device(s) found\n", pci_device_count));
    pci_self_check();

    return PCI_SUCCESSFUL;
}

LONG pci_find_device(UWORD vendor, UWORD device, UWORD index, PCI_HANDLE *handle)
{
    UWORD i;
    UWORD found;

    if (handle == 0)
        return PCI_GENERAL_ERROR;

    *handle = PCI_HANDLE_NONE;

    if (vendor == PCI_ANY_VENDOR)
        device = 0;

    found = 0;
    for (i = 0; i < pci_device_count; i++) {
        if ((vendor == PCI_ANY_VENDOR) ||
            ((pci_devices[i].vendor == vendor) && (pci_devices[i].device == device))) {
            if (found == index) {
                *handle = pci_devices[i].handle;
                return PCI_SUCCESSFUL;
            }
            found++;
        }
    }

    return PCI_DEVICE_NOT_FOUND;
}

static BOOL pci_class_matches(ULONG device_class, ULONG requested_class, ULONG requested_mask)
{
    ULONG mask;

    mask = PCI_CLASS_CODE_MASK;
    if ((requested_mask & PCI_CLASS_MASK_BASE) != 0UL)
        mask &= 0x0000ffffUL;
    if ((requested_mask & PCI_CLASS_MASK_SUBCLASS) != 0UL)
        mask &= 0x00ff00ffUL;
    if ((requested_mask & PCI_CLASS_MASK_PROGIF) != 0UL)
        mask &= 0x00ffff00UL;

    return (device_class & mask) == (requested_class & mask & PCI_CLASS_CODE_MASK);
}

static void pci_dummy_interrupt(void *param)
{
    (void)param;
}

static void pci_self_check(void)
{
    PCI_HANDLE handle;
    PCI_HANDLE all_handle;
    pci_mem_t mem;
    ULONG value;
    UWORD word;
    LONG ret;

    if (pci_device_count == 0)
        return;

    mem.address = 0UL;
    mem.length = 0UL;
    handle = pci_devices[0].handle;

    ret = pci_find_device(pci_devices[0].vendor, pci_devices[0].device, 0, &handle);
    if ((ret != PCI_SUCCESSFUL) || (handle != pci_devices[0].handle))
        KINFO(("pci: self-check exact lookup failed (%ld)\n", (long)ret));

    ret = pci_find_device(PCI_ANY_VENDOR, 0, 0, &all_handle);
    if ((ret != PCI_SUCCESSFUL) || (all_handle != pci_devices[0].handle))
        KINFO(("pci: self-check wildcard lookup failed (%ld)\n", (long)ret));

    ret = pci_find_classcode(pci_devices[0].classcode, PCI_CLASS_MASK_PROGIF, 0, &handle);
    if (ret != PCI_SUCCESSFUL)
        KINFO(("pci: self-check class lookup failed (%ld)\n", (long)ret));

    ret = pci_read_config_long(PCI_HANDLE_NONE, PCI_CONFIG_VENDOR_ID, &value);
    if (ret != PCI_BAD_HANDLE)
        KINFO(("pci: self-check invalid handle returned %ld\n", (long)ret));

    ret = pci_read_config_word(pci_devices[0].handle, 0xffU, &word);
    if (ret != PCI_BAD_REGISTER_NUMBER)
        KINFO(("pci: self-check invalid register returned %ld\n", (long)ret));

    if (pci_backend->firmware_assigned)
        return;

    ret = pci_hook_interrupt(pci_devices[0].handle, pci_dummy_interrupt, 0);
    if ((ret != PCI_SUCCESSFUL) && (ret != PCI_FUNC_NOT_SUPPORTED))
        KINFO(("pci: self-check interrupt hook returned %ld\n", (long)ret));
    if (ret == PCI_SUCCESSFUL)
        pci_unhook_interrupt(pci_devices[0].handle);

    ret = pci_virt_to_bus(pci_devices[0].handle, 0x40000000UL, &mem);
    if ((ret != PCI_SUCCESSFUL) || (mem.address != 0x40000000UL))
        KINFO(("pci: self-check RAM virt-to-bus failed (%ld, %08lx)\n",
               (long)ret, (unsigned long)mem.address));
}

LONG pci_find_classcode(ULONG classcode, ULONG mask, UWORD index, PCI_HANDLE *handle)
{
    UWORD i;
    UWORD found;

    if (handle == 0)
        return PCI_GENERAL_ERROR;

    *handle = PCI_HANDLE_NONE;

    found = 0;
    for (i = 0; i < pci_device_count; i++) {
        if (pci_class_matches(pci_devices[i].classcode, classcode, mask)) {
            if (found == index) {
                *handle = pci_devices[i].handle;
                return PCI_SUCCESSFUL;
            }
            found++;
        }
    }

    return PCI_DEVICE_NOT_FOUND;
}

LONG pci_get_location(PCI_HANDLE handle, UBYTE *bus, UBYTE *dev, UBYTE *func)
{
    const pci_device_t *device = pci_device_from_handle(handle);

    if (!device)
        return PCI_BAD_HANDLE;
    if (bus)
        *bus = device->bus;
    if (dev)
        *dev = device->dev;
    if (func)
        *func = device->func;
    return PCI_SUCCESSFUL;
}

LONG pci_read_config_byte(PCI_HANDLE handle, UWORD reg, UBYTE *value)
{
    ULONG raw;
    LONG ret;
    pci_device_t *device;

    if (value == 0)
        return PCI_GENERAL_ERROR;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;

    ret = pci_read_config_raw(device, reg, 1, &raw);
    if (ret == PCI_SUCCESSFUL)
        *value = (UBYTE)raw;
    return ret;
}

LONG pci_read_config_word(PCI_HANDLE handle, UWORD reg, UWORD *value)
{
    ULONG raw;
    LONG ret;
    pci_device_t *device;

    if (value == 0)
        return PCI_GENERAL_ERROR;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;

    ret = pci_read_config_raw(device, reg, 2, &raw);
    if (ret == PCI_SUCCESSFUL)
        *value = (UWORD)raw;
    return ret;
}

LONG pci_read_config_long(PCI_HANDLE handle, UWORD reg, ULONG *value)
{
    pci_device_t *device;

    if (value == 0)
        return PCI_GENERAL_ERROR;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    return pci_read_config_raw(device, reg, 4, value);
}

LONG pci_write_config_byte(PCI_HANDLE handle, UWORD reg, UBYTE value)
{
    pci_device_t *device;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    return pci_write_config_raw(device, reg, 1, (ULONG)value);
}

LONG pci_write_config_word(PCI_HANDLE handle, UWORD reg, UWORD value)
{
    pci_device_t *device;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    return pci_write_config_raw(device, reg, 2, (ULONG)value);
}

LONG pci_write_config_long(PCI_HANDLE handle, UWORD reg, ULONG value)
{
    pci_device_t *device;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    return pci_write_config_raw(device, reg, 4, value);
}

LONG pci_read_memory_bar(PCI_HANDLE handle, UWORD bar, UQUAD *address)
{
    pci_device_t *device = pci_device_from_handle(handle);
    UWORD slot, limit;

    if (!device)
        return PCI_BAD_HANDLE;
    if (!address)
        return PCI_GENERAL_ERROR;
    limit = pci_bar_limit(device);
    if (bar >= limit)
        return PCI_BAD_RESOURCE;
    for (slot = 0; slot <= bar; slot++) {
        UWORD reg = PCI_CONFIG_BAR0 + slot * 4U;
        ULONG low, high = 0;
        LONG result = pci_read_config_raw(device, reg, 4, &low);
        BOOL wide;

        if (result != PCI_SUCCESSFUL)
            return result;
        wide = !(low & PCI_BAR_IO) && (low & PCI_BAR_MEM_TYPE_MASK) == PCI_BAR_MEM_TYPE_64;
        if (slot != bar) {
            if (wide)
                slot++;
            continue;
        }
        if ((low & PCI_BAR_IO) || (!wide && (low & PCI_BAR_MEM_TYPE_MASK)))
            return PCI_BAD_RESOURCE;
        if (wide) {
            if (slot + 1U >= limit)
                return PCI_BAD_RESOURCE;
            result = pci_read_config_raw(device, reg + 4U, 4, &high);
            if (result != PCI_SUCCESSFUL)
                return result;
        }
        *address = ((UQUAD)high << 32) | (low & PCI_BAR_MEM_MASK);
        return *address ? PCI_SUCCESSFUL : PCI_BAD_RESOURCE;
    }
    return PCI_BAD_RESOURCE;
}

LONG pci_get_resource(PCI_HANDLE handle, UWORD bar, pci_resource_t *resource)
{
    pci_device_t *device;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;

    if ((bar >= PCI_MAX_BARS) || (resource == 0))
        return PCI_BAD_RESOURCE;

    if (device->resources[bar].length == 0UL)
        return PCI_BAD_RESOURCE;

    *resource = device->resources[bar];
    return PCI_SUCCESSFUL;
}

static LONG pci_find_resource_for_address(pci_device_t *device, BOOL io, ULONG address, UWORD size, pci_resource_t **resource)
{
    UWORD bar;
    ULONG end;
    pci_resource_t *candidate;

    if ((device == 0) || (resource == 0) || (size == 0U))
        return PCI_BAD_RESOURCE;

    /* PC descriptors contain bus addresses, not mapped CPU pointers. */
    if (pci_backend->firmware_assigned)
        return PCI_BAD_RESOURCE;

    if (((size == 2U) && ((address & 1UL) != 0UL)) ||
        ((size == 4U) && ((address & 3UL) != 0UL)))
        return PCI_BAD_RESOURCE;

    end = address + (ULONG)size;
    if (end < address)
        return PCI_BAD_RESOURCE;

    for (bar = 0; bar < PCI_MAX_BARS; bar++) {
        candidate = &device->resources[bar];
        if (candidate->length != 0UL) {
            if (((candidate->flags & PCI_RESOURCE_IO) != 0U) == io) {
                if (address >= candidate->start && end - candidate->start <= candidate->length) {
                    *resource = candidate;
                    return PCI_SUCCESSFUL;
                }
            }
        }
    }

    return PCI_BAD_RESOURCE;
}

static LONG pci_read_bus_byte(PCI_HANDLE handle, ULONG address, BOOL io, UBYTE *value)
{
    pci_device_t *device;
    pci_resource_t *resource;
    volatile UBYTE *ptr;

    if (value == 0)
        return PCI_GENERAL_ERROR;
    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (pci_find_resource_for_address(device, io, address, 1U, &resource) != PCI_SUCCESSFUL)
        return PCI_BAD_RESOURCE;
    ptr = (volatile UBYTE *)(uintptr_t)(address + resource->offset);
    *value = *ptr;
    return PCI_SUCCESSFUL;
}

static LONG pci_read_bus_word(PCI_HANDLE handle, ULONG address, BOOL io, UWORD *value)
{
    pci_device_t *device;
    pci_resource_t *resource;
    volatile UWORD *ptr;

    if (value == 0)
        return PCI_GENERAL_ERROR;
    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (pci_find_resource_for_address(device, io, address, 2U, &resource) != PCI_SUCCESSFUL)
        return PCI_BAD_RESOURCE;
    ptr = (volatile UWORD *)(uintptr_t)(address + resource->offset);
    *value = le2cpu16(*ptr);
    return PCI_SUCCESSFUL;
}

static LONG pci_read_bus_long(PCI_HANDLE handle, ULONG address, BOOL io, ULONG *value)
{
    pci_device_t *device;
    pci_resource_t *resource;
    volatile ULONG *ptr;

    if (value == 0)
        return PCI_GENERAL_ERROR;
    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (pci_find_resource_for_address(device, io, address, 4U, &resource) != PCI_SUCCESSFUL)
        return PCI_BAD_RESOURCE;
    ptr = (volatile ULONG *)(uintptr_t)(address + resource->offset);
    *value = le2cpu32(*ptr);
    return PCI_SUCCESSFUL;
}

static LONG pci_write_bus_byte(PCI_HANDLE handle, ULONG address, BOOL io, UBYTE value)
{
    pci_device_t *device;
    pci_resource_t *resource;
    volatile UBYTE *ptr;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (pci_find_resource_for_address(device, io, address, 1U, &resource) != PCI_SUCCESSFUL)
        return PCI_BAD_RESOURCE;
    ptr = (volatile UBYTE *)(uintptr_t)(address + resource->offset);
    *ptr = value;
    return PCI_SUCCESSFUL;
}

static LONG pci_write_bus_word(PCI_HANDLE handle, ULONG address, BOOL io, UWORD value)
{
    pci_device_t *device;
    pci_resource_t *resource;
    volatile UWORD *ptr;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (pci_find_resource_for_address(device, io, address, 2U, &resource) != PCI_SUCCESSFUL)
        return PCI_BAD_RESOURCE;
    ptr = (volatile UWORD *)(uintptr_t)(address + resource->offset);
    *ptr = cpu2le16(value);
    return PCI_SUCCESSFUL;
}

static LONG pci_write_bus_long(PCI_HANDLE handle, ULONG address, BOOL io, ULONG value)
{
    pci_device_t *device;
    pci_resource_t *resource;
    volatile ULONG *ptr;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (pci_find_resource_for_address(device, io, address, 4U, &resource) != PCI_SUCCESSFUL)
        return PCI_BAD_RESOURCE;
    ptr = (volatile ULONG *)(uintptr_t)(address + resource->offset);
    *ptr = cpu2le32(value);
    return PCI_SUCCESSFUL;
}

LONG pci_read_mem_byte(PCI_HANDLE handle, ULONG address, UBYTE *value)
{
    return pci_read_bus_byte(handle, address, FALSE, value);
}

LONG pci_read_mem_word(PCI_HANDLE handle, ULONG address, UWORD *value)
{
    return pci_read_bus_word(handle, address, FALSE, value);
}

LONG pci_read_mem_long(PCI_HANDLE handle, ULONG address, ULONG *value)
{
    return pci_read_bus_long(handle, address, FALSE, value);
}

LONG pci_write_mem_byte(PCI_HANDLE handle, ULONG address, UBYTE value)
{
    return pci_write_bus_byte(handle, address, FALSE, value);
}

LONG pci_write_mem_word(PCI_HANDLE handle, ULONG address, UWORD value)
{
    return pci_write_bus_word(handle, address, FALSE, value);
}

LONG pci_write_mem_long(PCI_HANDLE handle, ULONG address, ULONG value)
{
    return pci_write_bus_long(handle, address, FALSE, value);
}

LONG pci_read_io_byte(PCI_HANDLE handle, ULONG address, UBYTE *value)
{
    return pci_read_bus_byte(handle, address, TRUE, value);
}

LONG pci_read_io_word(PCI_HANDLE handle, ULONG address, UWORD *value)
{
    return pci_read_bus_word(handle, address, TRUE, value);
}

LONG pci_read_io_long(PCI_HANDLE handle, ULONG address, ULONG *value)
{
    return pci_read_bus_long(handle, address, TRUE, value);
}

LONG pci_write_io_byte(PCI_HANDLE handle, ULONG address, UBYTE value)
{
    return pci_write_bus_byte(handle, address, TRUE, value);
}

LONG pci_write_io_word(PCI_HANDLE handle, ULONG address, UWORD value)
{
    return pci_write_bus_word(handle, address, TRUE, value);
}

LONG pci_write_io_long(PCI_HANDLE handle, ULONG address, ULONG value)
{
    return pci_write_bus_long(handle, address, TRUE, value);
}

LONG pci_hook_interrupt(PCI_HANDLE handle, pci_interrupt_handler_t handler, void *param)
{
    pci_device_t *device;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (handler == 0)
        return PCI_GENERAL_ERROR;
    if ((pci_backend == 0) || (pci_backend->hook_interrupt == 0))
        return PCI_FUNC_NOT_SUPPORTED;
    return pci_backend->hook_interrupt(handle, device->interrupt_line, handler, param);
}

LONG pci_unhook_interrupt(PCI_HANDLE handle)
{
    pci_device_t *device;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if ((pci_backend == 0) || (pci_backend->unhook_interrupt == 0))
        return PCI_FUNC_NOT_SUPPORTED;
    return pci_backend->unhook_interrupt(handle, device->interrupt_line);
}

LONG pci_get_card_used(PCI_HANDLE handle, pci_card_callback_t *callback)
{
    pci_device_t *device;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (callback != 0)
        *callback = device->callback;
    return device->used;
}

LONG pci_set_card_used(PCI_HANDLE handle, pci_card_callback_t callback, LONG state)
{
    pci_device_t *device;

    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if ((state < 0) || (state > 3))
        return PCI_GENERAL_ERROR;
    if (state == 2)
        device->callback = callback;
    else
        device->callback = 0;
    device->used = state;
    return PCI_SUCCESSFUL;
}

LONG pci_get_pagesize(ULONG *pagesize)
{
    if (pagesize == 0)
        return PCI_GENERAL_ERROR;
    *pagesize = 0UL;
    return PCI_SUCCESSFUL;
}

LONG pci_virt_to_bus(PCI_HANDLE handle, ULONG address, pci_mem_t *mem)
{
    ULONG bus_address;
    LONG ret;
    pci_device_t *device;

    if (mem == 0)
        return PCI_GENERAL_ERROR;
    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (pci_backend->firmware_assigned)
        return PCI_FUNC_NOT_SUPPORTED;
    bus_address = address;
    if ((pci_backend != 0) && (pci_backend->phys_to_bus != 0)) {
        ret = pci_backend->phys_to_bus(address, FALSE, &bus_address);
        if (ret == PCI_BACKEND_UNMAPPABLE)
            return PCI_BAD_RESOURCE;
        if ((ret != PCI_SUCCESSFUL) && (ret != PCI_BAD_RESOURCE))
            return PCI_GENERAL_ERROR;
    }
    mem->address = bus_address;
    mem->length = 0xffffffffUL - address;
    return PCI_SUCCESSFUL;
}

LONG pci_bus_to_virt(PCI_HANDLE handle, ULONG address, pci_mem_t *mem)
{
    ULONG phys_address;
    LONG ret;
    pci_device_t *device;

    if (mem == 0)
        return PCI_GENERAL_ERROR;
    device = pci_device_from_handle(handle);
    if (device == 0)
        return PCI_BAD_HANDLE;
    if (pci_backend->firmware_assigned)
        return PCI_FUNC_NOT_SUPPORTED;
    phys_address = address;
    if ((pci_backend != 0) && (pci_backend->bus_to_phys != 0)) {
        ret = pci_backend->bus_to_phys(address, FALSE, &phys_address);
        if (ret == PCI_BACKEND_UNMAPPABLE)
            return PCI_BAD_RESOURCE;
        if ((ret != PCI_SUCCESSFUL) && (ret != PCI_BAD_RESOURCE))
            return PCI_GENERAL_ERROR;
    }
    mem->address = phys_address;
    mem->length = 0xffffffffUL - address;
    return PCI_SUCCESSFUL;
}

LONG pci_virt_to_phys(ULONG address, pci_mem_t *mem)
{
    if (mem == 0)
        return PCI_GENERAL_ERROR;
    if (pci_backend && pci_backend->firmware_assigned)
        return PCI_FUNC_NOT_SUPPORTED;
    mem->address = address;
    mem->length = 0xffffffffUL - address;
    return PCI_SUCCESSFUL;
}

LONG pci_phys_to_virt(ULONG address, pci_mem_t *mem)
{
    if (mem == 0)
        return PCI_GENERAL_ERROR;
    if (pci_backend && pci_backend->firmware_assigned)
        return PCI_FUNC_NOT_SUPPORTED;
    mem->address = address;
    mem->length = 0xffffffffUL - address;
    return PCI_SUCCESSFUL;
}

#endif /* CONF_WITH_PCI */
