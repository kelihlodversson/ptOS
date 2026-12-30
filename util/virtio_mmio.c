/*
 * virtio_mmio.c - modern virtio MMIO transport
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */
#include "config.h"
#include "portab.h"
#include "endian.h"
#include "string.h"
#include "virtio_transport.h"

#if CONF_WITH_HIGHER_HALF
#include "tosvars.h"
#endif

#if CONF_WITH_LWIP_LOOPBACK_TEST
#include "biosext.h"
#include "kprint.h"
#include "virtio_probe.h"
#endif

#if defined(MACHINE_VIRT_ARM)
#include "virt_memmap.h"
/* The transports, at their virtual addresses (see virt_memmap.h). */
#define VIRTIO_MMIO_BASE    VIRT_VIRTIO_MMIO_BASE
#define VIRTIO_MMIO_STRIDE  VIRT_VIRTIO_MMIO_STRIDE
#define VIRTIO_MMIO_COUNT   VIRT_VIRTIO_MMIO_COUNT
#define VIRTIO_PHYS_OFFSET  VIRT_RAM_BASE
#elif defined(MACHINE_VIRT_M68K)
#include "../bios/machine/virt-m68k/virt_mmu.h"
#define VIRTIO_MMIO_BASE    0xff010000UL
#define VIRTIO_MMIO_STRIDE  0x200UL
#define VIRTIO_MMIO_COUNT   128
#define VIRTIO_PHYS_OFFSET  0UL
#endif

#define VIRTIO_MAGIC  0x74726976UL   /* "virt" */

typedef struct
{
    volatile ULONG magic_value;         /* 0x000 */
    volatile ULONG version;             /* 0x004 */
    volatile ULONG device_id;           /* 0x008 */
    volatile ULONG vendor_id;           /* 0x00c */
    volatile ULONG device_features;     /* 0x010 */
    volatile ULONG device_features_sel; /* 0x014 */
    ULONG pad1[2];                      /* 0x018 */
    volatile ULONG driver_features;     /* 0x020 */
    volatile ULONG driver_features_sel; /* 0x024 */
    ULONG pad2[2];                      /* 0x028 */
    volatile ULONG queue_sel;           /* 0x030 */
    volatile ULONG queue_num_max;       /* 0x034 */
    volatile ULONG queue_num;           /* 0x038 */
    ULONG pad3[2];                      /* 0x03c */
    volatile ULONG queue_ready;         /* 0x044 */
    ULONG pad4[2];                      /* 0x048 */
    volatile ULONG queue_notify;        /* 0x050 */
    ULONG pad5[3];                      /* 0x054 */
    volatile ULONG interrupt_status;    /* 0x060 */
    volatile ULONG interrupt_ack;       /* 0x064 */
    ULONG pad6[2];                      /* 0x068 */
    volatile ULONG status;              /* 0x070 */
    ULONG pad7[3];                      /* 0x074 */
    volatile ULONG queue_desc_low;      /* 0x080 */
    volatile ULONG queue_desc_high;     /* 0x084 */
    ULONG pad8[2];                      /* 0x088 */
    volatile ULONG queue_driver_low;    /* 0x090 */
    volatile ULONG queue_driver_high;   /* 0x094 */
    ULONG pad9[2];                      /* 0x098 */
    volatile ULONG queue_device_low;    /* 0x0a0 */
    volatile ULONG queue_device_high;   /* 0x0a4 */
    ULONG pad10[21];                    /* 0x0a8 */
    volatile ULONG config_generation;   /* 0x0fc */
} VIRTIO_MMIO_REGS;

_Static_assert(sizeof(VIRTIO_MMIO_REGS) == 0x100, "virtio MMIO device config offset");

#if CONF_WITH_LWIP_LOOPBACK_TEST
/* Test-only device whose status readback refuses to acknowledge reset. */
static const volatile VIRTIO_MMIO_REGS *probe_unacknowledged_reset;
#endif

static ULONG vreg_read(volatile ULONG *reg)
{
    return le2cpu32(*reg);
}

static void vreg_write(volatile ULONG *reg, ULONG val)
{
    *reg = cpu2le32(val);
}

static volatile VIRTIO_MMIO_REGS *mmio_regs(const VIRTIO_DEV *dev)
{
    return (volatile VIRTIO_MMIO_REGS *)(uintptr_t)dev->base;
}

static UBYTE mmio_read_status(const VIRTIO_DEV *dev)
{
    volatile VIRTIO_MMIO_REGS *regs = mmio_regs(dev);
    UBYTE status = (UBYTE)vreg_read(&regs->status);

#if CONF_WITH_LWIP_LOOPBACK_TEST
    if (regs == probe_unacknowledged_reset)
        status |= VIRTIO_STATUS_DRIVER_OK;
#endif
    return status;
}

static BOOL mmio_write_status(VIRTIO_DEV *dev, UBYTE status)
{
    vreg_write(&mmio_regs(dev)->status, status);
    return TRUE;
}

static BOOL mmio_read_features(const VIRTIO_DEV *dev, UWORD word, ULONG *features)
{
    volatile VIRTIO_MMIO_REGS *regs = mmio_regs(dev);

    vreg_write(&regs->device_features_sel, word);
    *features = vreg_read(&regs->device_features);
    return TRUE;
}

static BOOL mmio_write_features(VIRTIO_DEV *dev, UWORD word, ULONG features)
{
    volatile VIRTIO_MMIO_REGS *regs = mmio_regs(dev);

    vreg_write(&regs->driver_features_sel, word);
    vreg_write(&regs->driver_features, features);
    return TRUE;
}

static BOOL mmio_read_generation(const VIRTIO_DEV *dev, ULONG *generation)
{
    *generation = vreg_read(&mmio_regs(dev)->config_generation);
    return TRUE;
}

static BOOL mmio_read_config(const VIRTIO_DEV *dev, ULONG offset, UWORD width, ULONG *value)
{
    const volatile UBYTE *config = (const volatile UBYTE *)(mmio_regs(dev) + 1);

    if (offset > VIRTIO_MMIO_STRIDE - sizeof(VIRTIO_MMIO_REGS) - width)
        return FALSE;
    if (width == 1)
        *value = config[offset];
    else
        *value = le2cpu16(*(const volatile UWORD *)(config + offset));
    return TRUE;
}

static BOOL mmio_prepare_queue(VIRTIO_DEV *dev, VIRTIO_QUEUE *queue, const VIRTIO_RING_ADDRESSES *address)
{
    volatile VIRTIO_MMIO_REGS *regs = mmio_regs(dev);

    vreg_write(&regs->queue_sel, queue->index);
    if (vreg_read(&regs->queue_ready) || vreg_read(&regs->queue_num_max) < VIRTIO_QUEUE_SIZE)
        return FALSE;

    vreg_write(&regs->queue_num, VIRTIO_QUEUE_SIZE);
    vreg_write(&regs->queue_desc_low, (ULONG)address->desc);
    vreg_write(&regs->queue_desc_high, 0);
    vreg_write(&regs->queue_driver_low, (ULONG)address->avail);
    vreg_write(&regs->queue_driver_high, 0);
    vreg_write(&regs->queue_device_low, (ULONG)address->used);
    vreg_write(&regs->queue_device_high, 0);
    return TRUE;
}

static BOOL mmio_enable_queue(VIRTIO_DEV *dev)
{
    volatile VIRTIO_MMIO_REGS *regs = mmio_regs(dev);

    vreg_write(&regs->queue_ready, 1);
    return vreg_read(&regs->queue_ready) != 0;
}

static BOOL mmio_dma_address(const VIRTIO_DEV *dev, const void *buf, ULONG length, UQUAD *address)
{
#if CONF_WITH_HIGHER_HALF
    uintptr_t start = (uintptr_t)buf;
    uintptr_t limit = (uintptr_t)phystop;

    /* Check the mapped RAM window before converting. Its first byte can
     * have physical address zero on virt-m68k. */
    if (start < VIRT_WINDOW_VBASE || start >= limit || length > limit - start)
        return FALSE;
    *address = VIRTIO_PHYS(dev, buf);
#else
    const UBYTE *last = (const UBYTE *)buf + length - 1U;
    ULONG start = VIRTIO_PHYS(dev, buf);
    ULONG end = VIRTIO_PHYS(dev, last);

    if (end < start || end - start != length - 1U)
        return FALSE;
    *address = start;
#endif
    return TRUE;
}

static BOOL mmio_notify(VIRTIO_QUEUE *queue)
{
    vreg_write(&mmio_regs(queue->owner)->queue_notify, queue->index);
    return TRUE;
}

static void mmio_ack_interrupt(VIRTIO_DEV *dev)
{
    volatile VIRTIO_MMIO_REGS *regs = mmio_regs(dev);

    vreg_write(&regs->interrupt_ack, vreg_read(&regs->interrupt_status));
}

static const struct virtio_transport mmio_transport = {
    .read_status = mmio_read_status,
    .write_status = mmio_write_status,
    .read_features = mmio_read_features,
    .write_features = mmio_write_features,
    .read_generation = mmio_read_generation,
    .read_config = mmio_read_config,
    .prepare_queue = mmio_prepare_queue,
    .enable_queue = mmio_enable_queue,
    .dma_address = mmio_dma_address,
    .notify = mmio_notify,
    .ack_interrupt = mmio_ack_interrupt,
};

static BOOL mmio_matches(ULONG base, UWORD want_device_id)
{
    volatile VIRTIO_MMIO_REGS *regs = (volatile VIRTIO_MMIO_REGS *)(uintptr_t)base;

    return vreg_read(&regs->magic_value) == VIRTIO_MAGIC && vreg_read(&regs->version) == 2 &&
           vreg_read(&regs->device_id) == want_device_id;
}

static BOOL mmio_open_slot(ULONG base, ULONG phys_offset, ULONG required, ULONG optional, VIRTIO_DEV *dev)
{
    if (virtio_owns_queue_storage(dev))
        return FALSE;
    dev->base = base;
    dev->phys_offset = phys_offset;
    dev->transport = &mmio_transport;
    return virtio_negotiate(dev, required, optional);
}

BOOL virtio_probe(ULONG base, UWORD want_device_id, VIRTIO_DEV *dev)
{
    return mmio_matches(base, want_device_id) && mmio_open_slot(base, 0, 0, 0, dev);
}

static BOOL mmio_open_nth(UWORD type, UWORD index, ULONG required, ULONG optional, VIRTIO_DEV *dev, WORD *slot)
{
    WORD current_slot;
    ULONG base;

    for (current_slot = 0; current_slot < VIRTIO_MMIO_COUNT; current_slot++)
    {
        base = VIRTIO_MMIO_BASE + (ULONG)current_slot * VIRTIO_MMIO_STRIDE;
        if (!mmio_matches(base, type))
            continue;
        if (index) {
            index--;
            continue;
        }
        if (!mmio_open_slot(base, VIRTIO_PHYS_OFFSET, required, optional, dev))
            return FALSE;
        if (slot)
            *slot = current_slot;
        return TRUE;
    }

    return FALSE;
}

BOOL virtio_find_device(UWORD type, WORD nth, VIRTIO_DEV *dev, WORD *slot)
{
    return nth >= 0 && mmio_open_nth(type, (UWORD)nth, 0, 0, dev, slot);
}

BOOL virtio_mmio_open(UWORD type, UWORD index, ULONG required, ULONG optional, VIRTIO_DEV *dev)
{
    return mmio_open_nth(type, index, required, optional, dev, NULL);
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
#define CHECK(expr) do { if (!(expr)) panic("virtio queue fixture: %s", #expr); } while (0)

void virtio_probe_queues(void)
{
    static VIRTIO_MMIO_REGS regs;
    static VIRTIO_DEV dev;
    static VIRTIO_QUEUE second;
    ULONG index, length;
#if CONF_WITH_HIGHER_HALF
    UQUAD address;
#endif
    unsigned head;

    memset(&regs, 0, sizeof(regs));
    regs.magic_value = cpu2le32(VIRTIO_MAGIC);
    regs.version = cpu2le32(2);
    regs.device_id = cpu2le32(1);
    regs.device_features = cpu2le32(1); /* VERSION_1 register bank */
    regs.queue_num_max = cpu2le32(VIRTIO_QUEUE_SIZE);
    CHECK(virtio_probe((ULONG)(uintptr_t)&regs, 1, &dev));
#if CONF_WITH_HIGHER_HALF
    CHECK(!virtio_dma_address(&dev, (const void *)(uintptr_t)1, 1, &address));
    CHECK(!virtio_dma_address(&dev, phystop, 1, &address));
    CHECK(!virtio_dma_address(&dev, phystop - 1, 2, &address));
    CHECK(virtio_dma_address(&dev, (const void *)(uintptr_t)VIRT_WINDOW_VBASE, 1, &address));
    CHECK(address == VIRTIO_PHYS_OFFSET);
#endif
    CHECK(!virtio_start(&dev));
    CHECK(virtio_attach_queue(&dev, &dev.queue0, 0));
    CHECK(vreg_read(&regs.status) == VIRTIO_READY_STATUS);
    CHECK(!virtio_queue_submit(&dev.queue0, 0));
    CHECK(!virtio_attach_queue(&dev, &second, 0));

    /* A real transport exposes a distinct QueueReady for each QueueSel. */
    regs.queue_ready = 0;
    CHECK(virtio_attach_queue(&dev, &second, 1));
    CHECK(vreg_read(&regs.queue_sel) == 1 && vreg_read(&regs.queue_ready) == 1);
    CHECK(vreg_read(&regs.queue_desc_low) == VIRTIO_PHYS(&dev, second.desc));
    CHECK(vreg_read(&regs.status) == VIRTIO_READY_STATUS && virtio_start(&dev));
    CHECK(virtio_device_healthy(&dev));
    vreg_write(&regs.status, VIRTIO_READY_STATUS | VIRTIO_STATUS_DRIVER_OK | VIRTIO_STATUS_NEEDS_RESET);
    CHECK(!virtio_device_healthy(&dev));
    vreg_write(&regs.status, VIRTIO_READY_STATUS | VIRTIO_STATUS_DRIVER_OK);
    CHECK(!virtio_attach_queue(&dev, &second, 2));
    CHECK(!virtio_queue_desc_set(&second, 0, 0, 64, VIRTIO_DESC_F_NEXT, VIRTIO_QUEUE_SIZE));
    CHECK(virtio_queue_desc_set(&second, 0, 0x5566778811223344ULL, 64, VIRTIO_DESC_F_WRITE, 0));
    CHECK(second.desc[0].addr_lo == cpu2le32(0x11223344) &&
          second.desc[0].addr_hi == cpu2le32(0x55667788) && second.desc[0].len == cpu2le32(64));
    CHECK(!dev.queue0.desc[0].len);

    for (head = 0; head < VIRTIO_QUEUE_SIZE; head++)
        CHECK(virtio_queue_submit(&dev.queue0, head));
    CHECK(!virtio_queue_submit(&dev.queue0, 0) && virtio_queue_submit(&second, 0));
    virtio_notify(&dev);
    CHECK(vreg_read(&regs.queue_notify) == 0);
    CHECK(virtio_queue_notify(&second) && vreg_read(&regs.queue_notify) == 1);

    second.used.idx = cpu2le16(2); /* Impossible with one submission. */
    virtio_flush_buffer(&second.used, sizeof(second.used));
    virtio_poll(&dev);
    CHECK(!second.done && !dev.queue0.done);
    second.used.idx = cpu2le16(1);
    second.used.ring[0].id = cpu2le32(0x10000);
    second.used.ring[0].len = cpu2le32(32);
    virtio_flush_buffer(&second.used, sizeof(second.used));
    regs.interrupt_status = cpu2le32(1);
    virtio_handle_interrupt(&dev);
    CHECK(vreg_read(&regs.interrupt_ack) == 1 && second.done && !dev.queue0.done);
    CHECK(virtio_queue_pop_used(&second, &index, &length) && index == 0x10000 && length == 32);
    CHECK(!virtio_pop_used(&dev, &index, &length) && !virtio_queue_pop_used(&second, &index, &length));
    probe_unacknowledged_reset = &regs;
    CHECK(!virtio_reset(&dev));
    probe_unacknowledged_reset = NULL;
    CHECK(!dev.running && !dev.negotiated && !virtio_queue_submit(&dev.queue0, 0) && !virtio_queue_submit(&second, 0));
    regs.interrupt_ack = 0;
    regs.interrupt_status = cpu2le32(1);
    dev.queue0.used.idx = cpu2le16(1);
    virtio_flush_buffer(&dev.queue0.used, sizeof(dev.queue0.used));
    virtio_handle_interrupt(&dev);
    CHECK(vreg_read(&regs.interrupt_ack) == 1 && !dev.queue0.done &&
          !virtio_queue_pop_used(&dev.queue0, &index, &length));
    CHECK(virtio_owns_queue_storage(&dev) && virtio_setup_queue(&dev) == VIRTIO_SETUP_DMA_PENDING);
    CHECK(dev.queues[0] == &dev.queue0 && dev.queues[1] == &second);
    CHECK(!virtio_probe((ULONG)(uintptr_t)&regs, 1, &dev));
    CHECK(dev.queue0.owner == &dev && second.owner == &dev);
    CHECK(virtio_reset(&dev) && !dev.queue0.owner && !second.owner);
    CHECK(!virtio_owns_queue_storage(&dev) && !dev.running && !dev.negotiated && !vreg_read(&regs.status));
    CHECK(!virtio_queue_submit(&second, 0) && !virtio_start(&dev));

    CHECK(virtio_probe((ULONG)(uintptr_t)&regs, 1, &dev));
    regs.queue_num_max = 0;
    CHECK(virtio_setup_queue(&dev) == VIRTIO_SETUP_FAILED);
    CHECK(!virtio_owns_queue_storage(&dev) && !dev.negotiated && !vreg_read(&regs.status));
    kprintf("native virtio MMIO independent queues and reset: PASS\r\n");
}
#endif
