/*
 * virtio.c - shared modern virtio device and split-ring lifecycle
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */
#include "config.h"
#include "portab.h"
#include "endian.h"
#include "string.h"
#include "virtio_transport.h"

#define VIRTIO_VERSION_1_HIGH 1U
#define VIRTIO_RESET_POLLS 10000U
#define VIRTIO_CONFIG_RETRIES 4U

_Static_assert(offsetof(VIRTIO_QUEUE, used) % VIRTIO_CACHE_LINE == 0, "virtio DMA used-ring alignment");
_Static_assert(offsetof(VIRTIO_QUEUE, owner) % VIRTIO_CACHE_LINE == 0, "virtio CPU queue state alignment");

BOOL virtio_owns_queue_storage(const VIRTIO_DEV *dev)
{
    unsigned i;

    for (i = 0; i < VIRTIO_MAX_QUEUES; i++) {
        if (dev->queues[i])
            return TRUE;
    }
    return FALSE;
}

BOOL virtio_reset(VIRTIO_DEV *dev)
{
    const struct virtio_transport *transport = dev->transport;
    unsigned polls, i;

    if (!transport)
        return FALSE;
    dev->running = FALSE;
    dev->negotiated = FALSE;
    dev->accepted_features = 0;
    if (!transport->write_status(dev, 0))
        return FALSE;
    for (polls = 0; polls < VIRTIO_RESET_POLLS; polls++) {
        if (!transport->read_status(dev))
            break;
    }
    if (polls == VIRTIO_RESET_POLLS || (transport->finish_reset && !transport->finish_reset(dev)))
        return FALSE;

    for (i = 0; i < VIRTIO_MAX_QUEUES; i++) {
        if (dev->queues[i]) {
            dev->queues[i]->owner = NULL;
            dev->queues[i] = NULL;
        }
    }
    dev->queue0.done = FALSE;
    return TRUE;
}

BOOL virtio_negotiate(VIRTIO_DEV *dev, ULONG required, ULONG optional)
{
    const struct virtio_transport *transport = dev->transport;
    ULONG high, accepted;

    if (virtio_owns_queue_storage(dev) || !virtio_reset(dev))
        return FALSE;
    if (!transport->write_status(dev, VIRTIO_STATUS_ACKNOWLEDGE) ||
        !transport->write_status(dev, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER) ||
        !transport->read_features(dev, 1, &high) || !(high & VIRTIO_VERSION_1_HIGH) ||
        !transport->read_features(dev, 0, &dev->features_low) ||
        (dev->features_low & required) != required)
        goto failed;
    accepted = required | (dev->features_low & optional);
    if (!transport->write_features(dev, 0, accepted) ||
        !transport->write_features(dev, 1, VIRTIO_VERSION_1_HIGH) ||
        !transport->write_status(dev, VIRTIO_READY_STATUS) ||
        (transport->read_status(dev) & (VIRTIO_READY_STATUS | VIRTIO_STATUS_NEEDS_RESET |
                                       VIRTIO_STATUS_FAILED)) != VIRTIO_READY_STATUS)
        goto failed;
    dev->accepted_features = accepted;
    dev->negotiated = TRUE;
    return TRUE;

failed:
    transport->write_status(dev, VIRTIO_STATUS_FAILED);
    virtio_reset(dev);
    return FALSE;
}

BOOL virtio_open(UWORD type, UWORD index, ULONG required, ULONG optional, VIRTIO_DEV *dev)
{
#if CONF_WITH_PCI_PC
    return virtio_pci_open(type, index, required, optional, dev);
#else
    return virtio_mmio_open(type, index, required, optional, dev);
#endif
}

static BOOL read_config(const VIRTIO_DEV *dev, ULONG offset, void *data, UWORD count, UWORD width)
{
    unsigned attempt;
    UWORD i;
    ULONG before, after, value;
    ULONG length = (ULONG)count * width;

    if (!dev->negotiated || !data || !length || offset > UINT32_MAX - (length - 1U) ||
        (offset & (width - 1U)))
        return FALSE;
    for (attempt = 0; attempt < VIRTIO_CONFIG_RETRIES; attempt++) {
        if (!dev->transport->read_generation(dev, &before))
            return FALSE;
        for (i = 0; i < count; i++) {
            if (!dev->transport->read_config(dev, offset + (ULONG)i * width, width, &value))
                return FALSE;
            if (width == 1)
                ((UBYTE *)data)[i] = (UBYTE)value;
            else
                ((UWORD *)data)[i] = (UWORD)value;
        }
        if (!dev->transport->read_generation(dev, &after))
            return FALSE;
        if (before == after)
            return TRUE;
    }
    return FALSE;
}

BOOL virtio_read_device_bytes(const VIRTIO_DEV *dev, ULONG offset, UBYTE *data, UWORD length)
{
    return read_config(dev, offset, data, length, 1);
}

BOOL virtio_read_device_word(const VIRTIO_DEV *dev, ULONG offset, UWORD *value)
{
    return read_config(dev, offset, value, 1, 2);
}

BOOL virtio_dma_address(const VIRTIO_DEV *dev, const void *buf, ULONG length, UQUAD *address)
{
    if (!dev->transport || !buf || !length || !address ||
        (uintptr_t)buf > UINTPTR_MAX - (length - 1U))
        return FALSE;
    return dev->transport->dma_address(dev, buf, length, address);
}

BOOL virtio_attach_queue(VIRTIO_DEV *dev, VIRTIO_QUEUE *queue, UWORD index)
{
    VIRTIO_RING_ADDRESSES address;

    if (!dev->negotiated || dev->running || index >= VIRTIO_MAX_QUEUES || dev->queues[index] || queue->owner)
        return FALSE;
    if (!virtio_dma_address(dev, queue->desc, sizeof(queue->desc), &address.desc) ||
        !virtio_dma_address(dev, &queue->avail, sizeof(queue->avail), &address.avail) ||
        !virtio_dma_address(dev, &queue->used, sizeof(queue->used), &address.used))
        return FALSE;

    memset(queue, 0, sizeof(*queue));
    queue->index = index;
    virtio_flush_buffer(queue->desc, sizeof(queue->desc));
    virtio_flush_buffer(&queue->avail, sizeof(queue->avail));
    virtio_flush_buffer(&queue->used, sizeof(queue->used));

    if (!dev->transport->prepare_queue(dev, queue, &address))
        return FALSE;
    queue->owner = dev;
    dev->queues[index] = queue;
    if (dev->transport->enable_queue(dev))
        return TRUE;

    /* Hardware may have accepted the enable even if the readback failed. */
    dev->negotiated = FALSE;
    return FALSE;
}

BOOL virtio_start(VIRTIO_DEV *dev)
{
    UBYTE required = VIRTIO_READY_STATUS | VIRTIO_STATUS_DRIVER_OK;

    if (!dev->negotiated || dev->running || !dev->queues[0])
        return FALSE;
    if (dev->transport->write_status(dev, required))
        dev->running = (dev->transport->read_status(dev) &
                        (required | VIRTIO_STATUS_NEEDS_RESET | VIRTIO_STATUS_FAILED)) == required;
    return dev->running;
}

BOOL virtio_device_healthy(const VIRTIO_DEV *dev)
{
    UBYTE required = VIRTIO_READY_STATUS | VIRTIO_STATUS_DRIVER_OK;
    UBYTE status;

    if (!dev->running)
        return FALSE;
    status = dev->transport->read_status(dev);
    return (status & (required | VIRTIO_STATUS_NEEDS_RESET | VIRTIO_STATUS_FAILED)) == required;
}

VIRTIO_SETUP_RESULT virtio_setup_queue(VIRTIO_DEV *dev)
{
    if (virtio_owns_queue_storage(dev))
        return VIRTIO_SETUP_DMA_PENDING;
    if (virtio_attach_queue(dev, &dev->queue0, 0) && virtio_start(dev))
        return VIRTIO_SETUP_OK;
    if (!virtio_reset(dev) && virtio_owns_queue_storage(dev))
        return VIRTIO_SETUP_DMA_PENDING;
    return VIRTIO_SETUP_FAILED;
}

ULONG virtio_features_low(const VIRTIO_DEV *dev)
{
    return dev->features_low;
}

BOOL virtio_queue_desc_set(VIRTIO_QUEUE *queue, UWORD index, UQUAD addr, ULONG len, UWORD flags, UWORD next)
{
    if (!queue->owner || index >= VIRTIO_QUEUE_SIZE || ((flags & VIRTIO_DESC_F_NEXT) && next >= VIRTIO_QUEUE_SIZE))
        return FALSE;
    queue->desc[index].addr_lo = cpu2le32((ULONG)addr);
    queue->desc[index].addr_hi = cpu2le32((ULONG)(addr >> 32));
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

BOOL virtio_queue_notify(VIRTIO_QUEUE *queue)
{
    if (!queue->owner || !queue->owner->running)
        return FALSE;
    virtio_flush_buffer(queue->desc, sizeof(queue->desc));
    virtio_flush_buffer(&queue->avail, sizeof(queue->avail));
    __asm__ volatile("" : : : "memory");
    return queue->owner->transport->notify(queue);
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
    unsigned i;

    if (!dev->transport)
        return;
    /* A timed-out reset can leave a level-triggered interrupt asserted. */
    dev->transport->ack_interrupt(dev);
    if (!dev->running)
        return;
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
    __asm__ volatile("" : : : "memory");
}

BOOL virtio_queue_has_used(const VIRTIO_QUEUE *queue)
{
    return queue->owner && queue->pop_idx != queue->last_used_idx;
}

BOOL virtio_queue_pop_used(VIRTIO_QUEUE *queue, ULONG *out_index, ULONG *out_len)
{
    UWORD slot;

    if (!virtio_queue_has_used(queue))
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
