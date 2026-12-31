/* Exercise the production provider with a controlled transport and clock. */
#include <stdio.h>
#include <string.h>
#include "emutos.h"
#include "biosdefs.h"
#include "gemerror.h"
#include "kowner.h"
#include "krandom.h"
#include "tosvars.h"
#include "virtio_rng.h"
#include "virtio_transport.h"
#undef assert
#include <assert.h>

volatile LONG hz_200;

static const struct virtio_transport transport = { 0 };
static VIRTIO_DEV *opened;
static UBYTE *dma_sample;
static ULONG completion_id, completion_length;
static unsigned submissions, resets, opens;
static BOOL present, healthy, can_reset = TRUE, pending, completed;

uintptr_t kowner_irq_save(void)
{
    return 0;
}

void kowner_irq_restore(uintptr_t flags)
{
    assert(flags == 0);
}

int kprintf(const char *format, ...)
{
    UNUSED(format);
    return 0;
}

BOOL virtio_open(UWORD type, UWORD index, ULONG required, ULONG optional, VIRTIO_DEV *dev)
{
    assert(type == 4 && index == 0 && required == 0 && optional == 0 && !opened);
    opens++;
    if (!present)
        return FALSE;
    dev->transport = &transport;
    opened = dev;
    return TRUE;
}

BOOL virtio_dma_address(const VIRTIO_DEV *dev, const void *buffer, ULONG length, UQUAD *address)
{
    assert(dev == opened && length == VIRTIO_CACHE_LINE);
    assert((uintptr_t)buffer % VIRTIO_CACHE_LINE == 0);
    dma_sample = (UBYTE *)buffer;
    *address = (uintptr_t)buffer;
    return TRUE;
}

VIRTIO_SETUP_RESULT virtio_setup_queue(VIRTIO_DEV *dev)
{
    assert(dev == opened);
    dev->queue0.owner = dev;
    return VIRTIO_SETUP_OK;
}

BOOL virtio_queue_desc_set(VIRTIO_QUEUE *queue, UWORD index, UQUAD address,
                           ULONG length, UWORD flags, UWORD next)
{
    assert(queue == &opened->queue0 && index == 0 && address == (uintptr_t)dma_sample);
    assert(length == 32 && flags == VIRTIO_DESC_F_WRITE && next == 0);
    return TRUE;
}

BOOL virtio_device_healthy(const VIRTIO_DEV *dev)
{
    assert(dev == opened);
    return healthy;
}

BOOL virtio_queue_submit(VIRTIO_QUEUE *queue, UWORD index)
{
    unsigned i;

    assert(queue == &opened->queue0 && index == 0 && !pending);
    for (i = 0; i < VIRTIO_CACHE_LINE; i++)
        assert(!dma_sample[i]);
    submissions++;
    pending = TRUE;
    return TRUE;
}

BOOL virtio_queue_notify(VIRTIO_QUEUE *queue)
{
    assert(queue == &opened->queue0 && pending);
    return TRUE;
}

void virtio_poll(VIRTIO_DEV *dev)
{
    assert(dev == opened && pending);
}

BOOL virtio_queue_pop_used(VIRTIO_QUEUE *queue, ULONG *index, ULONG *length)
{
    assert(queue == &opened->queue0 && pending);
    if (!completed)
        return FALSE;
    *index = completion_id;
    *length = completion_length;
    pending = completed = FALSE;
    return TRUE;
}

BOOL virtio_reset(VIRTIO_DEV *dev)
{
    assert(dev == opened);
    resets++;
    if (!can_reset)
        return FALSE;
    dev->queue0.owner = NULL;
    opened = NULL;
    pending = completed = FALSE;
    return TRUE;
}

void virtio_flush_buffer(void *buffer, ULONG length)
{
    assert(buffer == dma_sample && length == VIRTIO_CACHE_LINE);
}

void virtio_invalidate_buffer(void *buffer, ULONG length)
{
    assert(buffer == dma_sample && length == VIRTIO_CACHE_LINE && !pending);
}

static void advance(ULONG ticks)
{
    hz_200 = (LONG)((ULONG)hz_200 + ticks);
    virtio_rng_poll();
}

static void finish_request(ULONG index, ULONG length)
{
    assert(pending);
    /* The host changes the DMA area. Its reported length can be malformed. */
    memset(dma_sample, 0xa5, 32);
    completion_id = index;
    completion_length = length;
    completed = TRUE;
    advance(1);
}

static void test_partial_and_refill(void)
{
    present = healthy = TRUE;
    hz_200 = (LONG)(UINT32_MAX - 2U);
    virtio_rng_init();
    assert(pending && submissions == 1 && !krandom_ready());
    finish_request(0, 16);
    assert(!pending && !krandom_ready() && !dma_sample[0]);
    virtio_rng_poll();
    assert(submissions == 1);
    advance(1);
    assert(pending && submissions == 2);
    finish_request(0, 16);
    assert(krandom_ready() && !pending && !dma_sample[0]);

    advance(60U * CLOCKS_PER_SEC - 1);
    assert(submissions == 2);
    advance(1);
    assert(pending && submissions == 3);
    healthy = FALSE;
    advance(1);
    assert(!opened && resets == 1 && krandom_ready());
    krandom_invalidate();
}

static void test_bad_completion(ULONG index, ULONG length)
{
    healthy = TRUE;
    virtio_rng_init();
    finish_request(index, length);
    assert(!opened && !krandom_ready() && !dma_sample[0]);
}

static void test_timeout_and_reset_retry(void)
{
    unsigned open_count;

    virtio_rng_init();
    assert(pending && opened);
    can_reset = FALSE;
    dma_sample[0] = 0xa5;
    advance(2U * CLOCKS_PER_SEC);
    assert(opened && pending && dma_sample[0] == 0xa5);
    assert(!krandom_ready());
    open_count = opens;
    virtio_rng_init();
    advance(2U * CLOCKS_PER_SEC);
    assert(opens == open_count && pending && dma_sample[0] == 0xa5);
    can_reset = TRUE;
    virtio_rng_stop();
    assert(!opened && !pending && !dma_sample[0]);
}

int main(void)
{
    uint8_t byte = 0x5a;

    virtio_rng_init();
    advance(1);
    assert(opens == 1 && !opened && !submissions && !resets);
    assert(krandom_read(&byte, 1) == EAGAIN && byte == 0x5a);
    test_partial_and_refill();
    test_bad_completion(0x10000, 16);
    test_bad_completion(0, 33);
    test_bad_completion(0, 0);
    test_timeout_and_reset_retry();
    assert(krandom_read(&byte, 1) == EAGAIN && byte == 0x5a);
    puts("Virtio entropy admission, partial credits, refill and DMA reset passed.");
    return 0;
}
