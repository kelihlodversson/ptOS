/* Trusted modern virtio entropy device. GPL version 2 or later. */
#include "emutos.h"
#include "biosdefs.h"
#include "gemerror.h"
#include "krandom.h"
#include "string.h"
#include "tosvars.h"
#include "virtio.h"
#include "virtio_rng.h"

#define VIRTIO_RNG_ID 4
#define ENTROPY_REQUEST_BYTES 32U
#define ENTROPY_TIMEOUT_TICKS (2U * CLOCKS_PER_SEC)
#define ENTROPY_REFILL_TICKS (60U * CLOCKS_PER_SEC)

/* One polled queue and its one owned DMA buffer. The device IRQ stays masked
 * on MMIO and PCI. After boot, only the scheduler root advances this state.
 * Shutdown calls stop after scheduler admission has closed.
 */
static VIRTIO_DEV device;
static UBYTE sample[VIRTIO_CACHE_LINE] __attribute__((aligned(VIRTIO_CACHE_LINE)));
static enum {
    ENTROPY_OFFLINE, ENTROPY_IDLE, ENTROPY_PENDING
} state;
static ULONG started, next_poll, deadline;
static unsigned batch_bytes, completions;
static BOOL reported_ready;

static void clear_sample(void)
{
    memset(sample, 0, sizeof(sample));
    virtio_flush_buffer(sample, sizeof(sample));
}

void virtio_rng_stop(void)
{
    state = ENTROPY_OFFLINE;
    if (!device.transport)
        return;
    if (!virtio_reset(&device)) {
        /* Both the ring and sample are static and stay reserved for DMA.
         * Leave the binding intact so a later stop may retry reset.
         */
        kprintf("virtio-rng: reset failed, DMA storage retained\r\n");
        return;
    }
    device.transport = NULL;
    virtio_invalidate_buffer(sample, sizeof(sample));
    clear_sample();
}

static void provider_fault(const char *reason)
{
    kprintf("virtio-rng: %s\r\n", reason);
    virtio_rng_stop();
}

void virtio_rng_init(void)
{
    UQUAD address;

    if (device.transport)
        return;
    if (!virtio_open(VIRTIO_RNG_ID, 0, 0, 0, &device)) {
        virtio_rng_stop();
        kprintf("virtio-rng: no usable device\r\n");
        return;
    }
    if (!virtio_dma_address(&device, sample, sizeof(sample), &address) ||
        virtio_setup_queue(&device) != VIRTIO_SETUP_OK ||
        !virtio_queue_desc_set(&device.queue0, 0, address, ENTROPY_REQUEST_BYTES,
                               VIRTIO_DESC_F_WRITE, 0)) {
        provider_fault("queue initialization failed");
        return;
    }

    started = next_poll = (ULONG)hz_200;
    batch_bytes = completions = 0;
    reported_ready = FALSE;
    state = ENTROPY_IDLE;
    virtio_rng_poll();
}

void virtio_rng_poll(void)
{
    ULONG now, index, length;
    LONG result;

    if (state == ENTROPY_OFFLINE)
        return;
    now = (ULONG)hz_200;
    if ((LONG)(now - next_poll) < 0)
        return;
    next_poll = now + 1;
    if (!virtio_device_healthy(&device)) {
        provider_fault("device stopped");
        return;
    }

    if (state == ENTROPY_IDLE) {
        clear_sample();
        if (!virtio_queue_submit(&device.queue0, 0) ||
            !virtio_queue_notify(&device.queue0)) {
            provider_fault("request submission failed");
            return;
        }
        state = ENTROPY_PENDING;
        deadline = now + ENTROPY_TIMEOUT_TICKS;
        return;
    }

    virtio_poll(&device);
    if (!virtio_queue_pop_used(&device.queue0, &index, &length)) {
        if ((LONG)(now - deadline) >= 0)
            provider_fault("request timed out");
        return;
    }
    if (index != 0 || !length || length > ENTROPY_REQUEST_BYTES) {
        provider_fault("invalid request completion");
        return;
    }

    virtio_invalidate_buffer(sample, sizeof(sample));
    result = krandom_mix(sample, length, 8U * length);
    clear_sample();
    if (result != E_OK) {
        provider_fault("entropy input rejected");
        return;
    }
    if (!reported_ready)
        completions++;
    state = ENTROPY_IDLE;
    batch_bytes += length;
    if (batch_bytes >= ENTROPY_REQUEST_BYTES) {
        batch_bytes = 0;
        next_poll = now + ENTROPY_REFILL_TICKS;
        if (!reported_ready && krandom_ready()) {
            kprintf("virtio-rng: CSPRNG ready in %lu ticks after %u completions\r\n",
                    (unsigned long)(now - started), completions);
            reported_ready = TRUE;
        }
    }
}
