/* Modern virtio PCI configuration discovery. GPL version 2 or later. */
#include "emutos.h"
#include "kowner.h"
#include "virtio_pci.h"

#if CONF_WITH_LWIP_LOOPBACK_TEST
#include "biosext.h"
#include "kprint.h"
#include "virtio_probe.h"
#endif

#define VIRTIO_PCI_VENDOR 0x1af4U
#define VIRTIO_PCI_MODERN_BASE 0x1040U
#define VIRTIO_PCI_MODERN_TYPES 64U
#define PCI_CAP_VENDOR 0x09U
#define PCI_CAP_MIN_OFFSET 0x40U

#define VIRTIO_CAP_COMMON 1U
#define VIRTIO_CAP_NOTIFY 2U
#define VIRTIO_CAP_ISR 3U
#define VIRTIO_CAP_DEVICE 4U
#define VIRTIO_CAP_PCI_CFG 5U

#define VIRTIO_CAP_HEADER_SIZE 4U
#define VIRTIO_CAP_BAR 4U
#define VIRTIO_CAP_OFFSET 8U
#define VIRTIO_CAP_LENGTH 12U
#define VIRTIO_CAP_EXTRA 16U
#define VIRTIO_CAP_SIZE 16U
#define VIRTIO_CAP_EXTENDED_SIZE 20U
#define VIRTIO_COMMON_SIZE 56U

static LONG read_region(PCI_HANDLE handle, UBYTE cap, VIRTIO_PCI_REGION *region, ULONG minimum)
{
    VIRTIO_PCI_REGION found;
    LONG result;

    if (region->length)
        return PCI_SUCCESSFUL;
    if (pci_read_config_byte(handle, cap + VIRTIO_CAP_BAR, &found.bar) != PCI_SUCCESSFUL ||
        pci_read_config_long(handle, cap + VIRTIO_CAP_OFFSET, &found.offset) != PCI_SUCCESSFUL ||
        pci_read_config_long(handle, cap + VIRTIO_CAP_LENGTH, &found.length) != PCI_SUCCESSFUL)
        return PCI_GENERAL_ERROR;
    if (found.bar >= PCI_MAX_BARS || found.length < minimum || found.offset > UINT32_MAX - found.length)
        return PCI_BAD_RESOURCE;
    result = pci_read_memory_bar(handle, found.bar, &found.base);
    if (result == PCI_SUCCESSFUL)
        *region = found;
    /* A device may also offer an I/O BAR for the same capability. */
    return result == PCI_BAD_RESOURCE ? PCI_SUCCESSFUL : result;
}

static LONG read_capability(VIRTIO_PCI_DEVICE *device, UBYTE cap, UBYTE length, UBYTE type)
{
    LONG result;

    /* Other capability formats need not contain the region fields. */
    if (length < VIRTIO_CAP_HEADER_SIZE || type < VIRTIO_CAP_COMMON || type > VIRTIO_CAP_PCI_CFG)
        return PCI_SUCCESSFUL;
    if (length < VIRTIO_CAP_SIZE || (unsigned)cap + length > 256U)
        return PCI_BAD_RESOURCE;
    switch (type) {
    case VIRTIO_CAP_COMMON:
        return read_region(device->handle, cap, &device->common, VIRTIO_COMMON_SIZE);
    case VIRTIO_CAP_NOTIFY:
        if (length < VIRTIO_CAP_EXTENDED_SIZE)
            return PCI_BAD_RESOURCE;
        if (device->notify.length)
            return PCI_SUCCESSFUL;
        result = read_region(device->handle, cap, &device->notify, sizeof(UWORD));
        if (result != PCI_SUCCESSFUL || !device->notify.length)
            return result;
        return pci_read_config_long(device->handle, cap + VIRTIO_CAP_EXTRA, &device->notify_multiplier);
    case VIRTIO_CAP_ISR:
        return read_region(device->handle, cap, &device->isr, sizeof(UBYTE));
    case VIRTIO_CAP_DEVICE:
        return read_region(device->handle, cap, &device->device, sizeof(UBYTE));
    case VIRTIO_CAP_PCI_CFG:
        if (length < VIRTIO_CAP_EXTENDED_SIZE)
            return PCI_BAD_RESOURCE;
        if (!device->config_cap)
            device->config_cap = cap;
        break;
    }
    return PCI_SUCCESSFUL;
}

LONG virtio_pci_find(UWORD type, UWORD index, VIRTIO_PCI_DEVICE *device)
{
    VIRTIO_PCI_DEVICE found = {0};
    UQUAD visited = 0;
    UWORD status;
    UBYTE cap;
    LONG result;

    if (!device || !type || type >= VIRTIO_PCI_MODERN_TYPES)
        return PCI_GENERAL_ERROR;
    result = pci_find_device(VIRTIO_PCI_VENDOR, VIRTIO_PCI_MODERN_BASE + type, index, &found.handle);
    if (result != PCI_SUCCESSFUL)
        return result;
    if (pci_read_config_word(found.handle, PCI_CONFIG_STATUS, &status) != PCI_SUCCESSFUL ||
        pci_read_config_byte(found.handle, PCI_CONFIG_CAPABILITIES, &cap) != PCI_SUCCESSFUL)
        return PCI_GENERAL_ERROR;
    if (!(status & PCI_STATUS_CAPABILITIES))
        return PCI_BAD_RESOURCE;
    while (cap) {
        ULONG header;
        UQUAD bit = (UQUAD)1 << (cap / 4U);

        if (cap < PCI_CAP_MIN_OFFSET || (cap & 3U) || (visited & bit))
            return PCI_BAD_RESOURCE;
        visited |= bit;
        result = pci_read_config_long(found.handle, cap, &header);
        if (result != PCI_SUCCESSFUL)
            return result;
        if ((UBYTE)header == PCI_CAP_VENDOR) {
            result = read_capability(&found, cap, (UBYTE)(header >> 16), (UBYTE)(header >> 24));
            if (result != PCI_SUCCESSFUL)
                return result;
        }
        cap = (UBYTE)(header >> 8);
    }
    if (!found.common.length || !found.notify.length || !found.isr.length || !found.config_cap)
        return PCI_BAD_RESOURCE;
    *device = found;
    return PCI_SUCCESSFUL;
}

LONG virtio_pci_read_common_word(const VIRTIO_PCI_DEVICE *device, ULONG offset, UWORD *value)
{
    uintptr_t irq;
    UBYTE saved_bar;
    ULONG saved_offset, saved_length;
    UWORD cap, result_value;
    PCI_HANDLE handle;
    LONG result = PCI_GENERAL_ERROR, restore;

    if (!device || !value || device->config_cap < PCI_CAP_MIN_OFFSET ||
        (device->config_cap & 3U) || device->config_cap > 256U - VIRTIO_CAP_EXTENDED_SIZE ||
        device->common.bar >= PCI_MAX_BARS || device->common.length < sizeof(UWORD) ||
        offset > device->common.length - sizeof(UWORD) || device->common.offset > UINT32_MAX - offset ||
        ((device->common.offset + offset) & 1U))
        return PCI_BAD_REGISTER_NUMBER;
    cap = device->config_cap;
    handle = device->handle;
    irq = kowner_irq_save();
    if (pci_read_config_byte(handle, cap + VIRTIO_CAP_BAR, &saved_bar) != PCI_SUCCESSFUL ||
        pci_read_config_long(handle, cap + VIRTIO_CAP_OFFSET, &saved_offset) != PCI_SUCCESSFUL ||
        pci_read_config_long(handle, cap + VIRTIO_CAP_LENGTH, &saved_length) != PCI_SUCCESSFUL)
        goto done;

    if (pci_write_config_byte(handle, cap + VIRTIO_CAP_BAR, device->common.bar) == PCI_SUCCESSFUL &&
        pci_write_config_long(handle, cap + VIRTIO_CAP_OFFSET, device->common.offset + offset) == PCI_SUCCESSFUL &&
        pci_write_config_long(handle, cap + VIRTIO_CAP_LENGTH, sizeof(UWORD)) == PCI_SUCCESSFUL)
        result = pci_read_config_word(handle, cap + VIRTIO_CAP_EXTRA, &result_value);

    restore = pci_write_config_long(handle, cap + VIRTIO_CAP_LENGTH, saved_length);
    restore |= pci_write_config_long(handle, cap + VIRTIO_CAP_OFFSET, saved_offset);
    restore |= pci_write_config_byte(handle, cap + VIRTIO_CAP_BAR, saved_bar);
    if (restore != PCI_SUCCESSFUL)
        result = PCI_SET_FAILED;
    if (result == PCI_SUCCESSFUL)
        *value = result_value;

done:
    kowner_irq_restore(irq);
    return result;
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
#define CHECK(expr) do { if (!(expr)) panic("virtio PCI fixture: %s", #expr); } while (0)
#define VIRTIO_CAP_VENDOR_DATA 9U

static void probe_rng_config(UWORD index)
{
    VIRTIO_PCI_DEVICE device;
    UWORD command, queues = 0;
    UBYTE bar, saved_bar;
    ULONG offset, length, saved_offset, saved_length, low, high;
    LONG result;

    /* A modern QEMU virtio-rng function provides one queue. The probe neither
     * negotiates features nor enables bus mastering or requests entropy. */
    CHECK(virtio_pci_find(4, index, &device) == PCI_SUCCESSFUL);
    CHECK(pci_read_config_long(device.handle, PCI_CONFIG_BAR0 + 4U * device.common.bar, &low) == PCI_SUCCESSFUL);
    CHECK((low & 7U) == 4U);
    CHECK(pci_read_config_long(device.handle, PCI_CONFIG_BAR0 + 4U * (device.common.bar + 1U), &high) == PCI_SUCCESSFUL);
    CHECK(device.common.base == (((UQUAD)high << 32) | (low & ~15UL)));
    CHECK(pci_read_config_word(device.handle, PCI_CONFIG_COMMAND, &command) == PCI_SUCCESSFUL);
    CHECK(pci_read_config_byte(device.handle, device.config_cap + VIRTIO_CAP_BAR, &saved_bar) == PCI_SUCCESSFUL);
    CHECK(pci_read_config_long(device.handle, device.config_cap + VIRTIO_CAP_OFFSET, &saved_offset) == PCI_SUCCESSFUL);
    CHECK(pci_read_config_long(device.handle, device.config_cap + VIRTIO_CAP_LENGTH, &saved_length) == PCI_SUCCESSFUL);

    if (!(command & PCI_COMMAND_MEMORY))
        CHECK(pci_write_config_word(device.handle, PCI_CONFIG_COMMAND, command | PCI_COMMAND_MEMORY) == PCI_SUCCESSFUL);
    result = virtio_pci_read_common_word(&device, 18, &queues);
    if (!(command & PCI_COMMAND_MEMORY))
        CHECK(pci_write_config_word(device.handle, PCI_CONFIG_COMMAND, command) == PCI_SUCCESSFUL);
    CHECK(result == PCI_SUCCESSFUL && queues == 1);
    CHECK(virtio_pci_read_common_word(&device, device.common.length, &queues) == PCI_BAD_REGISTER_NUMBER);
    CHECK(pci_read_config_byte(device.handle, device.config_cap + VIRTIO_CAP_BAR, &bar) == PCI_SUCCESSFUL);
    CHECK(pci_read_config_long(device.handle, device.config_cap + VIRTIO_CAP_OFFSET, &offset) == PCI_SUCCESSFUL);
    CHECK(pci_read_config_long(device.handle, device.config_cap + VIRTIO_CAP_LENGTH, &length) == PCI_SUCCESSFUL);
    CHECK(bar == saved_bar && offset == saved_offset && length == saved_length);
    kprintf("native virtio PCI firmware BAR %08lx:%08lx and config window: PASS\r\n",
            (unsigned long)high, (unsigned long)(device.common.base & UINT32_MAX));
}

void virtio_probe_pci(void)
{
    VIRTIO_PCI_DEVICE unused = {0};
    PCI_HANDLE bridge;
    UBYTE secondary;

    CHECK(read_capability(&unused, PCI_CAP_MIN_OFFSET, 6, VIRTIO_CAP_VENDOR_DATA) == PCI_SUCCESSFUL);
    CHECK(read_capability(&unused, PCI_CAP_MIN_OFFSET, 6, VIRTIO_CAP_COMMON) == PCI_BAD_RESOURCE);
    probe_rng_config(0);
    /* QEMU reserves subordinate buses on the first bridge so that the
     * second bridge's RNG tests discovery beyond the old eight-bus limit. */
    CHECK(pci_find_device(0x1b36, 0x0001, 1, &bridge) == PCI_SUCCESSFUL);
    CHECK(pci_read_config_byte(bridge, PCI_CONFIG_SECONDARY_BUS, &secondary) == PCI_SUCCESSFUL);
    CHECK(secondary >= 8U);
    probe_rng_config(1);
    kprintf("native virtio PCI bridge bus %u: PASS\r\n", (unsigned)secondary);
    probe_rng_config(2);
    kprintf("native virtio PCI independent root: PASS\r\n");
}
#endif
