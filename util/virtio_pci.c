/* Modern virtio PCI configuration discovery. GPL version 2 or later. */
#include "emutos.h"
#include "kowner.h"
#include "../bios/arch/x86_64/pgtable.h"
#include "virtio_transport.h"

#if CONF_WITH_LWIP_LOOPBACK_TEST
#include "biosext.h"
#include "kprint.h"
#include "string.h"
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

/* Fields in virtio_pci_common_cfg (virtio specification, PCI transport). */
#define PCI_COMMON_DEVICE_FEATURE_SELECT 0U
#define PCI_COMMON_DEVICE_FEATURE        4U
#define PCI_COMMON_DRIVER_FEATURE_SELECT 8U
#define PCI_COMMON_DRIVER_FEATURE        12U
#define PCI_COMMON_NUM_QUEUES            18U
#define PCI_COMMON_DEVICE_STATUS         20U
#define PCI_COMMON_CONFIG_GENERATION     21U
#define PCI_COMMON_QUEUE_SELECT          22U
#define PCI_COMMON_QUEUE_SIZE            24U
#define PCI_COMMON_QUEUE_ENABLE          28U
#define PCI_COMMON_QUEUE_NOTIFY_OFF      30U
#define PCI_COMMON_QUEUE_DESC            32U
#define PCI_COMMON_QUEUE_DRIVER          40U
#define PCI_COMMON_QUEUE_DEVICE          48U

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

static LONG config_data_access(PCI_HANDLE handle, UWORD reg, UWORD width, BOOL write, ULONG *data)
{
    UBYTE byte;
    UWORD word;
    LONG result;

    if (write) {
        switch (width) {
        case 1: return pci_write_config_byte(handle, reg, (UBYTE)*data);
        case 2: return pci_write_config_word(handle, reg, (UWORD)*data);
        default: return pci_write_config_long(handle, reg, *data);
        }
    }

    switch (width) {
    case 1:
        result = pci_read_config_byte(handle, reg, &byte);
        if (result == PCI_SUCCESSFUL)
            *data = byte;
        return result;
    case 2:
        result = pci_read_config_word(handle, reg, &word);
        if (result == PCI_SUCCESSFUL)
            *data = word;
        return result;
    default:
        return pci_read_config_long(handle, reg, data);
    }
}

static LONG access_region(const VIRTIO_PCI_DEVICE *device, const VIRTIO_PCI_REGION *region,
                          ULONG offset, UWORD width, BOOL write, ULONG *value)
{
    uintptr_t irq;
    UBYTE saved_bar;
    ULONG saved_offset, saved_length;
    ULONG data = write ? *value : 0;
    UWORD cap;
    PCI_HANDLE handle;
    LONG result = PCI_GENERAL_ERROR, restore;

    if (device->config_cap < PCI_CAP_MIN_OFFSET || (device->config_cap & 3U) ||
        device->config_cap > 256U - VIRTIO_CAP_EXTENDED_SIZE ||
        (width != 1U && width != 2U && width != 4U) ||
        region->bar >= PCI_MAX_BARS || region->length < width ||
        offset > region->length - width || region->offset > UINT32_MAX - offset ||
        ((region->offset + offset) & (width - 1U)))
        return PCI_BAD_REGISTER_NUMBER;

    cap = device->config_cap;
    handle = device->handle;
    irq = kowner_irq_save();
    if (pci_read_config_byte(handle, cap + VIRTIO_CAP_BAR, &saved_bar) != PCI_SUCCESSFUL ||
        pci_read_config_long(handle, cap + VIRTIO_CAP_OFFSET, &saved_offset) != PCI_SUCCESSFUL ||
        pci_read_config_long(handle, cap + VIRTIO_CAP_LENGTH, &saved_length) != PCI_SUCCESSFUL)
        goto done;

    if (pci_write_config_byte(handle, cap + VIRTIO_CAP_BAR, region->bar) == PCI_SUCCESSFUL &&
        pci_write_config_long(handle, cap + VIRTIO_CAP_OFFSET, region->offset + offset) == PCI_SUCCESSFUL &&
        pci_write_config_long(handle, cap + VIRTIO_CAP_LENGTH, width) == PCI_SUCCESSFUL)
        result = config_data_access(handle, cap + VIRTIO_CAP_EXTRA, width, write, &data);

    restore = pci_write_config_long(handle, cap + VIRTIO_CAP_LENGTH, saved_length);
    restore |= pci_write_config_long(handle, cap + VIRTIO_CAP_OFFSET, saved_offset);
    restore |= pci_write_config_byte(handle, cap + VIRTIO_CAP_BAR, saved_bar);
    if (restore != PCI_SUCCESSFUL)
        result = PCI_SET_FAILED;
    if (result == PCI_SUCCESSFUL && !write)
        *value = data;

done:
    kowner_irq_restore(irq);
    return result;
}

LONG virtio_pci_read_common_word(const VIRTIO_PCI_DEVICE *device, ULONG offset, UWORD *value)
{
    ULONG data;
    LONG result;

    if (!device || !value)
        return PCI_BAD_REGISTER_NUMBER;
    result = access_region(device, &device->common, offset, 2, FALSE, &data);
    if (result == PCI_SUCCESSFUL)
        *value = (UWORD)data;
    return result;
}

static BOOL common_read(const VIRTIO_DEV *dev, ULONG reg, UWORD size, ULONG *value)
{
    return access_region(&dev->pci, &dev->pci.common, reg, size, FALSE, value) == PCI_SUCCESSFUL;
}

static BOOL common_write(const VIRTIO_DEV *dev, ULONG reg, UWORD size, ULONG value)
{
    return access_region(&dev->pci, &dev->pci.common, reg, size, TRUE, &value) == PCI_SUCCESSFUL;
}

static BOOL common_write_address(const VIRTIO_DEV *dev, ULONG reg, UQUAD address)
{
    return common_write(dev, reg, 4, (ULONG)address) &&
           common_write(dev, reg + 4U, 4, (ULONG)(address >> 32));
}

static UBYTE pci_read_device_status(const VIRTIO_DEV *dev)
{
    ULONG status;

    return common_read(dev, PCI_COMMON_DEVICE_STATUS, 1, &status) ? (UBYTE)status : VIRTIO_STATUS_FAILED;
}

static BOOL pci_write_device_status(VIRTIO_DEV *dev, UBYTE status)
{
    UWORD command;

    if (!dev->pci_claimed || (status & VIRTIO_STATUS_DRIVER_OK)) {
        command = (dev->pci_command & ~PCI_COMMAND_BUS_MASTER) | PCI_COMMAND_MEMORY | PCI_COMMAND_INTX_DISABLE;
        if (status & VIRTIO_STATUS_DRIVER_OK)
            command |= PCI_COMMAND_BUS_MASTER;
        if (pci_write_config_word(dev->pci.handle, PCI_CONFIG_COMMAND, command) != PCI_SUCCESSFUL)
            return FALSE;
        dev->pci_claimed = TRUE;
    }
    return common_write(dev, PCI_COMMON_DEVICE_STATUS, 1, status);
}

static BOOL pci_finish_device_reset(VIRTIO_DEV *dev)
{
    if (pci_write_config_word(dev->pci.handle, PCI_CONFIG_COMMAND, dev->pci_command) != PCI_SUCCESSFUL)
        return FALSE;
    dev->pci_claimed = FALSE;
    return TRUE;
}

static BOOL pci_read_device_features(const VIRTIO_DEV *dev, UWORD word, ULONG *features)
{
    return common_write(dev, PCI_COMMON_DEVICE_FEATURE_SELECT, 4, word) &&
           common_read(dev, PCI_COMMON_DEVICE_FEATURE, 4, features);
}

static BOOL pci_write_driver_features(VIRTIO_DEV *dev, UWORD word, ULONG features)
{
    return common_write(dev, PCI_COMMON_DRIVER_FEATURE_SELECT, 4, word) &&
           common_write(dev, PCI_COMMON_DRIVER_FEATURE, 4, features);
}

static BOOL pci_read_generation(const VIRTIO_DEV *dev, ULONG *generation)
{
    return common_read(dev, PCI_COMMON_CONFIG_GENERATION, 1, generation);
}

static BOOL pci_read_device_config(const VIRTIO_DEV *dev, ULONG offset, UWORD width, ULONG *value)
{
    return access_region(&dev->pci, &dev->pci.device, offset, width, FALSE, value) == PCI_SUCCESSFUL;
}

static BOOL pci_prepare_queue(VIRTIO_DEV *dev, VIRTIO_QUEUE *queue, const VIRTIO_RING_ADDRESSES *address)
{
    ULONG count, enabled, size, off;
    UQUAD doorbell;

    if (!common_read(dev, PCI_COMMON_NUM_QUEUES, 2, &count) || queue->index >= count ||
        !common_write(dev, PCI_COMMON_QUEUE_SELECT, 2, queue->index) ||
        !common_read(dev, PCI_COMMON_QUEUE_ENABLE, 2, &enabled) || enabled ||
        !common_read(dev, PCI_COMMON_QUEUE_SIZE, 2, &size) || size < VIRTIO_QUEUE_SIZE ||
        !common_read(dev, PCI_COMMON_QUEUE_NOTIFY_OFF, 2, &off))
        return FALSE;
    doorbell = (UQUAD)off * dev->pci.notify_multiplier;
    if (doorbell > dev->pci.notify.length - sizeof(UWORD) ||
        ((dev->pci.notify.offset + (ULONG)doorbell) & 1U))
        return FALSE;

    queue->notify_offset = (ULONG)doorbell;
    return common_write(dev, PCI_COMMON_QUEUE_SIZE, 2, VIRTIO_QUEUE_SIZE) &&
           common_write_address(dev, PCI_COMMON_QUEUE_DESC, address->desc) &&
           common_write_address(dev, PCI_COMMON_QUEUE_DRIVER, address->avail) &&
           common_write_address(dev, PCI_COMMON_QUEUE_DEVICE, address->used);
}

static BOOL pci_enable_queue(VIRTIO_DEV *dev)
{
    ULONG enabled;

    return common_write(dev, PCI_COMMON_QUEUE_ENABLE, 2, 1) &&
           common_read(dev, PCI_COMMON_QUEUE_ENABLE, 2, &enabled) && enabled == 1;
}

static BOOL pci_dma_address(const VIRTIO_DEV *dev, const void *buf, ULONG length, UQUAD *address)
{
    UNUSED(dev);
    return x86_64_kernel_image_phys(buf, length, address);
}

static BOOL pci_notify_queue(VIRTIO_QUEUE *queue)
{
    const VIRTIO_PCI_DEVICE *pci = &queue->owner->pci;
    ULONG index = queue->index;

    return access_region(pci, &pci->notify, queue->notify_offset, 2, TRUE, &index) == PCI_SUCCESSFUL;
}

static void pci_ack_device_interrupt(VIRTIO_DEV *dev)
{
    ULONG isr;

    /* With INTx disabled, polling still clears the device ISR on read. */
    if (dev->pci_claimed)
        access_region(&dev->pci, &dev->pci.isr, 0, 1, FALSE, &isr);
}

static const struct virtio_transport pci_transport = {
    .read_status = pci_read_device_status,
    .write_status = pci_write_device_status,
    .read_features = pci_read_device_features,
    .write_features = pci_write_driver_features,
    .read_generation = pci_read_generation,
    .read_config = pci_read_device_config,
    .prepare_queue = pci_prepare_queue,
    .enable_queue = pci_enable_queue,
    .finish_reset = pci_finish_device_reset,
    .dma_address = pci_dma_address,
    .notify = pci_notify_queue,
    .ack_interrupt = pci_ack_device_interrupt,
};

BOOL virtio_pci_open(UWORD type, UWORD index, ULONG required, ULONG optional, VIRTIO_DEV *dev)
{
    VIRTIO_PCI_DEVICE pci;
    UWORD command;

    if (!dev || dev->running || dev->pci_claimed || virtio_owns_queue_storage(dev))
        return FALSE;
    if (virtio_pci_find(type, index, &pci) != PCI_SUCCESSFUL ||
        pci_read_config_word(pci.handle, PCI_CONFIG_COMMAND, &command) != PCI_SUCCESSFUL)
        return FALSE;

    dev->pci = pci;
    dev->pci_command = command;
    dev->transport = &pci_transport;
    return virtio_negotiate(dev, required, optional);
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
    result = virtio_pci_read_common_word(&device, PCI_COMMON_NUM_QUEUES, &queues);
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

static void probe_rng_dma(UWORD device_index)
{
    static VIRTIO_DEV dev;
    static VIRTIO_QUEUE second;
    static UBYTE buffer[32] __attribute__((aligned(VIRTIO_CACHE_LINE)));
    UWORD command;
    UQUAD address;
    ULONG index, length;
    unsigned polls;
    UBYTE initial[sizeof(buffer)];

    CHECK(virtio_pci_open(4, device_index, 0, 0, &dev));
    CHECK(!virtio_start(&dev));
    CHECK(!virtio_attach_queue(&dev, &second, 1));
    CHECK(!virtio_dma_address(&dev, (const void *)(uintptr_t)1, sizeof(buffer), &address));
    CHECK(virtio_dma_address(&dev, buffer, sizeof(buffer), &address));
    CHECK(virtio_setup_queue(&dev) == VIRTIO_SETUP_OK);
    CHECK(pci_read_config_word(dev.pci.handle, PCI_CONFIG_COMMAND, &command) == PCI_SUCCESSFUL);
    CHECK((command & (PCI_COMMAND_BUS_MASTER | PCI_COMMAND_INTX_DISABLE)) ==
          (PCI_COMMAND_BUS_MASTER | PCI_COMMAND_INTX_DISABLE));

    memset(initial, 0xa5, sizeof(initial));
    memcpy(buffer, initial, sizeof(buffer));
    CHECK(virtio_queue_desc_set(&dev.queue0, 0, address, sizeof(buffer), VIRTIO_DESC_F_WRITE, 0));
    CHECK(virtio_queue_submit(&dev.queue0, 0));
    CHECK(virtio_queue_notify(&dev.queue0));
    for (polls = 0; polls < 100000U && !dev.queue0.done; polls++)
        virtio_poll(&dev);
    CHECK(virtio_queue_pop_used(&dev.queue0, &index, &length));
    CHECK(index == 0 && length == sizeof(buffer));
    virtio_invalidate_buffer(buffer, sizeof(buffer));
    CHECK(memcmp(buffer, initial, sizeof(buffer)));

    CHECK(virtio_reset(&dev) && !virtio_owns_queue_storage(&dev));
    CHECK(!virtio_queue_submit(&dev.queue0, 0));
    CHECK(pci_read_config_word(dev.pci.handle, PCI_CONFIG_COMMAND, &command) == PCI_SUCCESSFUL);
    CHECK(command == dev.pci_command);
    kprintf("native virtio PCI split-ring DMA and reset: PASS\r\n");
}

void virtio_probe_pci(void)
{
    VIRTIO_PCI_DEVICE unused = {0};
    PCI_HANDLE bridge;
    UBYTE secondary;
    /* Trusted profiles reserve the first RNG function for the provider. */
    UWORD first_fixture = CONF_WITH_TRUSTED_VIRTIO_RNG ? 1 : 0;
    LONG result;

    CHECK(read_capability(&unused, PCI_CAP_MIN_OFFSET, 6, VIRTIO_CAP_VENDOR_DATA) == PCI_SUCCESSFUL);
    CHECK(read_capability(&unused, PCI_CAP_MIN_OFFSET, 6, VIRTIO_CAP_COMMON) == PCI_BAD_RESOURCE);
    result = virtio_pci_find(4, first_fixture, &unused);
    if (result == PCI_DEVICE_NOT_FOUND)
        return;                        /* The main suite requires the PCI fixture receipts. */
    CHECK(result == PCI_SUCCESSFUL);
    probe_rng_config(first_fixture);
    /* QEMU reserves subordinate buses on the first bridge so that the
     * second bridge's RNG tests discovery beyond the old eight-bus limit. */
    CHECK(pci_find_device(0x1b36, 0x0001, 1, &bridge) == PCI_SUCCESSFUL);
    CHECK(pci_read_config_byte(bridge, PCI_CONFIG_SECONDARY_BUS, &secondary) == PCI_SUCCESSFUL);
    CHECK(secondary >= 8U);
    probe_rng_config(first_fixture + 1);
    kprintf("native virtio PCI bridge bus %u: PASS\r\n", (unsigned)secondary);
    probe_rng_config(first_fixture + 2);
    kprintf("native virtio PCI independent root: PASS\r\n");
    probe_rng_dma(first_fixture);
}
#endif
