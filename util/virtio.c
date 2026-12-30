/*
 * virtio.c - shared virtio-mmio transport (modern/version-2 only)
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */
#include "config.h"
#include "portab.h"
#include "endian.h"
#include "string.h"
#include "virtio.h"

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
#define VIRTIO_MMIO_BASE    0xff010000UL
#define VIRTIO_MMIO_STRIDE  0x200UL
#define VIRTIO_MMIO_COUNT   128
#define VIRTIO_PHYS_OFFSET  0UL
#endif

#define VIRTIO_MAGIC  0x74726976UL   /* "virt" */

#define VIRTIO_STATUS_ACKNOWLEDGE  0x01
#define VIRTIO_STATUS_DRIVER       0x02
#define VIRTIO_STATUS_DRIVER_OK    0x04
#define VIRTIO_STATUS_FEATURES_OK  0x08
#define VIRTIO_STATUS_NEEDS_RESET  0x40
#define VIRTIO_STATUS_FAILED       0x80
#define VIRTIO_READY_STATUS (VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK)
#define VIRTIO_RESET_POLLS 10000U

_Static_assert(offsetof(VIRTIO_QUEUE, used) % VIRTIO_CACHE_LINE == 0, "virtio DMA used-ring alignment");
_Static_assert(offsetof(VIRTIO_QUEUE, owner) % VIRTIO_CACHE_LINE == 0, "virtio CPU queue state alignment");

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

static BOOL reset_mmio(volatile VIRTIO_MMIO_REGS *regs)
{
    unsigned polls;

    vreg_write(&regs->status, 0);
    for (polls = 0; polls < VIRTIO_RESET_POLLS; polls++) {
        ULONG status = vreg_read(&regs->status);

#if CONF_WITH_LWIP_LOOPBACK_TEST
        if (regs == probe_unacknowledged_reset)
            status |= VIRTIO_STATUS_DRIVER_OK;
#endif
        if (!status)
            return TRUE;
    }
    return FALSE;
}

BOOL virtio_owns_queue_storage(const VIRTIO_DEV *dev)
{
    unsigned i;

    for (i = 0; i < VIRTIO_MAX_QUEUES; i++) {
        if (dev->queues[i])
            return TRUE;
    }
    return FALSE;
}

BOOL virtio_probe(ULONG base, UWORD want_device_id, VIRTIO_DEV *dev)
{
    volatile VIRTIO_MMIO_REGS *regs = (volatile VIRTIO_MMIO_REGS *)base;
    ULONG feat_hi;

    if (virtio_owns_queue_storage(dev))
        return FALSE;
    if (vreg_read(&regs->magic_value) != VIRTIO_MAGIC)
        return FALSE;
    if (vreg_read(&regs->version) != 2)
        return FALSE;
    if (vreg_read(&regs->device_id) != (ULONG)want_device_id)
        return FALSE;

    if (!reset_mmio(regs))
        return FALSE;
    vreg_write(&regs->status, VIRTIO_STATUS_ACKNOWLEDGE);
    vreg_write(&regs->status, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);

    vreg_write(&regs->device_features_sel, 1);
    feat_hi = vreg_read(&regs->device_features);
    if (!(feat_hi & 1))   /* VIRTIO_F_VERSION_1 is bit 32 (bit 0 of the sel=1 word) */
    {
        vreg_write(&regs->status, VIRTIO_STATUS_FAILED);
        return FALSE;
    }

    vreg_write(&regs->driver_features_sel, 0);
    vreg_write(&regs->driver_features, 0);
    vreg_write(&regs->driver_features_sel, 1);
    vreg_write(&regs->driver_features, 1);

    vreg_write(&regs->status, VIRTIO_READY_STATUS);
    if (!(vreg_read(&regs->status) & VIRTIO_STATUS_FEATURES_OK))
    {
        vreg_write(&regs->status, VIRTIO_STATUS_FAILED);
        return FALSE;
    }

    dev->base = base;
    dev->phys_offset = 0;
    memset(dev->queues, 0, sizeof(dev->queues));
    dev->queue0.owner = NULL;
    dev->queue0.done = FALSE;
    dev->negotiated = TRUE;
    dev->running = FALSE;
    return TRUE;
}

BOOL virtio_find_device(UWORD want_device_id, WORD nth, VIRTIO_DEV *dev, WORD *slot)
{
    WORD current_slot;
    ULONG base;

    for (current_slot = 0; current_slot < VIRTIO_MMIO_COUNT; current_slot++)
    {
        base = VIRTIO_MMIO_BASE + (ULONG)current_slot * VIRTIO_MMIO_STRIDE;
        if (!virtio_probe(base, want_device_id, dev))
            continue;
        if (nth--)
            continue;

        dev->phys_offset = VIRTIO_PHYS_OFFSET;
        if (slot)
            *slot = current_slot;
        return TRUE;
    }

    return FALSE;
}

BOOL virtio_attach_queue(VIRTIO_DEV *dev, VIRTIO_QUEUE *queue, UWORD index)
{
    volatile VIRTIO_MMIO_REGS *regs = (volatile VIRTIO_MMIO_REGS *)dev->base;

    if (!dev->negotiated || dev->running || index >= VIRTIO_MAX_QUEUES || dev->queues[index] || queue->owner)
        return FALSE;
    vreg_write(&regs->queue_sel, index);
    if (vreg_read(&regs->queue_ready) || vreg_read(&regs->queue_num_max) < VIRTIO_QUEUE_SIZE)
        return FALSE;

    memset(queue, 0, sizeof(*queue));
    queue->owner = dev;
    queue->index = index;
    virtio_flush_buffer(queue->desc, sizeof(queue->desc));
    virtio_flush_buffer(&queue->avail, sizeof(queue->avail));
    virtio_flush_buffer(&queue->used, sizeof(queue->used));

    vreg_write(&regs->queue_num, VIRTIO_QUEUE_SIZE);
    vreg_write(&regs->queue_desc_low,   VIRTIO_PHYS(dev, queue->desc));
    vreg_write(&regs->queue_desc_high,  0);
    vreg_write(&regs->queue_driver_low, VIRTIO_PHYS(dev, &queue->avail));
    vreg_write(&regs->queue_driver_high,0);
    vreg_write(&regs->queue_device_low, VIRTIO_PHYS(dev, &queue->used));
    vreg_write(&regs->queue_device_high,0);
    vreg_write(&regs->queue_ready, 1);
    if (!vreg_read(&regs->queue_ready)) {
        queue->owner = NULL;
        return FALSE;
    }
    dev->queues[index] = queue;
    return TRUE;
}

BOOL virtio_start(VIRTIO_DEV *dev)
{
    volatile VIRTIO_MMIO_REGS *regs = (volatile VIRTIO_MMIO_REGS *)dev->base;
    ULONG required = VIRTIO_READY_STATUS | VIRTIO_STATUS_DRIVER_OK;

    if (!dev->negotiated || dev->running || !dev->queues[0])
        return FALSE;
    vreg_write(&regs->status, required);
    dev->running = (vreg_read(&regs->status) & (required | VIRTIO_STATUS_NEEDS_RESET | VIRTIO_STATUS_FAILED)) == required;
    return dev->running;
}

BOOL virtio_reset(VIRTIO_DEV *dev)
{
    volatile VIRTIO_MMIO_REGS *regs = (volatile VIRTIO_MMIO_REGS *)dev->base;
    unsigned i;

    if (!dev->base)
        return FALSE;
    dev->running = FALSE;
    dev->negotiated = FALSE;
    if (!reset_mmio(regs))
        return FALSE;
    for (i = 0; i < VIRTIO_MAX_QUEUES; i++) {
        if (dev->queues[i]) {
            dev->queues[i]->owner = NULL;
            dev->queues[i] = NULL;
        }
    }
    return TRUE;
}

VIRTIO_SETUP_RESULT virtio_setup_queue(VIRTIO_DEV *dev)
{
    if (virtio_owns_queue_storage(dev))
        return VIRTIO_SETUP_DMA_PENDING;
    if (!virtio_attach_queue(dev, &dev->queue0, 0))
        return VIRTIO_SETUP_FAILED;
    if (virtio_start(dev))
        return VIRTIO_SETUP_OK;
    return virtio_reset(dev) ? VIRTIO_SETUP_FAILED : VIRTIO_SETUP_DMA_PENDING;
}

ULONG virtio_features_low(const VIRTIO_DEV *dev)
{
    volatile VIRTIO_MMIO_REGS *regs = (volatile VIRTIO_MMIO_REGS *)dev->base;

    vreg_write(&regs->device_features_sel,0);
    return vreg_read(&regs->device_features);
}

BOOL virtio_queue_desc_set(VIRTIO_QUEUE *queue, UWORD index, ULONG addr, ULONG len, UWORD flags, UWORD next)
{
    if (!queue->owner || index >= VIRTIO_QUEUE_SIZE || ((flags & VIRTIO_DESC_F_NEXT) && next >= VIRTIO_QUEUE_SIZE))
        return FALSE;
    queue->desc[index].addr_lo = cpu2le32(addr);
    queue->desc[index].addr_hi = cpu2le32(0);
    queue->desc[index].len     = cpu2le32(len);
    queue->desc[index].flags   = cpu2le16(flags);
    queue->desc[index].next    = cpu2le16(next);
    return TRUE;
}

void virtio_desc_set(VIRTIO_DEV *dev, UWORD index, ULONG addr, ULONG len, UWORD flags, UWORD next)
{
    virtio_queue_desc_set(&dev->queue0, index, addr, len, flags, next);
}

BOOL virtio_queue_submit(VIRTIO_QUEUE *queue, UWORD head_index)
{
    UWORD index = le2cpu16(queue->avail.idx);

    if (!queue->owner || !queue->owner->running || head_index >= VIRTIO_QUEUE_SIZE ||
        (UWORD)(index - queue->last_used_idx) >= VIRTIO_QUEUE_SIZE)
        return FALSE;
    queue->done = FALSE;
    queue->avail.ring[index % VIRTIO_QUEUE_SIZE] = cpu2le16(head_index);
    queue->avail.idx = cpu2le16(index + 1);
    return TRUE;
}

void virtio_submit(VIRTIO_DEV *dev, UWORD head_index)
{
    virtio_queue_submit(&dev->queue0, head_index);
}

#if ARCH_ARM
extern void flush_data_cache(void *start, long size);
extern void invalidate_data_cache(void *start, long size);
#endif

void virtio_queue_notify(VIRTIO_QUEUE *queue)
{
    volatile VIRTIO_MMIO_REGS *regs;

    if (!queue->owner || !queue->owner->running)
        return;
    regs = (volatile VIRTIO_MMIO_REGS *)queue->owner->base;
    virtio_flush_buffer(queue->desc, sizeof(queue->desc));
    virtio_flush_buffer(&queue->avail, sizeof(queue->avail));
    __asm__ volatile("" : : : "memory");
    vreg_write(&regs->queue_notify, queue->index);
}

void virtio_notify(VIRTIO_DEV *dev)
{
    virtio_queue_notify(&dev->queue0);
}

static void check_completion(VIRTIO_QUEUE *queue)
{
    UWORD used, pending;

    virtio_invalidate_buffer(&queue->used, sizeof(queue->used));
    used = le2cpu16(queue->used.idx);
    pending = (UWORD)(le2cpu16(queue->avail.idx) - queue->last_used_idx);
    if (used != queue->last_used_idx && (UWORD)(used - queue->last_used_idx) <= pending) {
        queue->last_used_idx = used;
        queue->done = TRUE;
    }
}

void virtio_handle_interrupt(VIRTIO_DEV *dev)
{
    volatile VIRTIO_MMIO_REGS *regs = (volatile VIRTIO_MMIO_REGS *)dev->base;
    ULONG isr = vreg_read(&regs->interrupt_status);
    unsigned i;

    vreg_write(&regs->interrupt_ack, isr);
    for (i = 0; i < VIRTIO_MAX_QUEUES; i++) {
        if (dev->queues[i])
            check_completion(dev->queues[i]);
    }
}

void virtio_poll(VIRTIO_DEV *dev)
{
    virtio_handle_interrupt(dev);
}

void virtio_flush_buffer(void *start, ULONG size)
{
#if ARCH_ARM
    flush_data_cache(start, size);
#else
    UNUSED(start);
    UNUSED(size);
#endif
}

void virtio_invalidate_buffer(void *start, ULONG size)
{
#if ARCH_ARM
    invalidate_data_cache(start, size);
#else
    UNUSED(start);
    UNUSED(size);
#endif
}

BOOL virtio_queue_pop_used(VIRTIO_QUEUE *queue, ULONG *out_index, ULONG *out_len)
{
    UWORD slot;

    if (!queue->owner || queue->pop_idx == queue->last_used_idx)
        return FALSE;

    slot = queue->pop_idx % VIRTIO_QUEUE_SIZE;
    *out_index = le2cpu32(queue->used.ring[slot].id);
    *out_len = le2cpu32(queue->used.ring[slot].len);
    queue->pop_idx++;

    return TRUE;
}

BOOL virtio_pop_used(VIRTIO_DEV *dev, ULONG *out_index, ULONG *out_len)
{
    return virtio_queue_pop_used(&dev->queue0, out_index, out_len);
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
#define CHECK(expr) do { if (!(expr)) panic("virtio queue fixture: %s", #expr); } while (0)

void virtio_probe_queues(void)
{
    static VIRTIO_MMIO_REGS regs;
    static VIRTIO_DEV dev;
    static VIRTIO_QUEUE second;
    ULONG index, length;
    unsigned head;

    memset(&regs, 0, sizeof(regs));
    regs.magic_value = cpu2le32(VIRTIO_MAGIC);
    regs.version = cpu2le32(2);
    regs.device_id = cpu2le32(1);
    regs.device_features = cpu2le32(1); /* VERSION_1 register bank */
    regs.queue_num_max = cpu2le32(VIRTIO_QUEUE_SIZE);
    CHECK(virtio_probe((ULONG)(uintptr_t)&regs, 1, &dev));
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
    CHECK(!virtio_attach_queue(&dev, &second, 2));
    CHECK(!virtio_queue_desc_set(&second, 0, 0, 64, VIRTIO_DESC_F_NEXT, VIRTIO_QUEUE_SIZE));
    CHECK(virtio_queue_desc_set(&second, 0, 0x11223344, 64, VIRTIO_DESC_F_WRITE, 0));
    CHECK(second.desc[0].addr_lo == cpu2le32(0x11223344) && second.desc[0].len == cpu2le32(64));
    CHECK(!dev.queue0.desc[0].len);

    for (head = 0; head < VIRTIO_QUEUE_SIZE; head++)
        CHECK(virtio_queue_submit(&dev.queue0, head));
    CHECK(!virtio_queue_submit(&dev.queue0, 0) && virtio_queue_submit(&second, 0));
    virtio_notify(&dev);
    CHECK(vreg_read(&regs.queue_notify) == 0);
    virtio_queue_notify(&second);
    CHECK(vreg_read(&regs.queue_notify) == 1);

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
    CHECK(virtio_owns_queue_storage(&dev) && virtio_setup_queue(&dev) == VIRTIO_SETUP_DMA_PENDING);
    CHECK(dev.queues[0] == &dev.queue0 && dev.queues[1] == &second);
    CHECK(!virtio_probe((ULONG)(uintptr_t)&regs, 1, &dev));
    CHECK(dev.queue0.owner == &dev && second.owner == &dev);
    CHECK(virtio_reset(&dev) && !dev.queue0.owner && !second.owner);
    CHECK(!virtio_owns_queue_storage(&dev) && !dev.running && !dev.negotiated && !vreg_read(&regs.status));
    CHECK(!virtio_queue_submit(&second, 0) && !virtio_start(&dev));
    kprintf("native virtio MMIO independent queues and reset: PASS\r\n");
}
#endif
