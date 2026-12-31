/*
 * virtio.h - shared modern virtio split-ring transport
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */
#ifndef VIRTIO_H
#define VIRTIO_H

#include "config.h"
#include "portab.h"

#if CONF_WITH_PCI_PC
#include "virtio_pci.h"
#endif

#define VIRTIO_QUEUE_SIZE  8   /* descriptors/ring slots per queue; power of two */
#define VIRTIO_MAX_QUEUES 4

/* Conservative upper bound for this port's ARM D-cache line size (also fine
 * as a no-op on m68k, which never invalidates anything). */
#define VIRTIO_CACHE_LINE  64

#define VIRTIO_DESC_F_NEXT   1
#define VIRTIO_DESC_F_WRITE  2

/* One virtqueue descriptor. Fields are stored LE-encoded (see virtio_desc_set()
 * in virtio.c) since the device reads this memory directly, regardless of
 * guest endianness. */
typedef struct
{
    ULONG addr_lo;
    ULONG addr_hi;
    ULONG len;
    UWORD flags;
    UWORD next;
} VIRTIO_DESC;

typedef struct
{
    UWORD flags;
    UWORD idx;
    UWORD ring[VIRTIO_QUEUE_SIZE];
    UWORD used_event;
} VIRTIO_AVAIL;

typedef struct
{
    ULONG id;
    ULONG len;
} VIRTIO_USED_ELEM;

typedef struct
{
    UWORD flags;
    UWORD idx;
    VIRTIO_USED_ELEM ring[VIRTIO_QUEUE_SIZE];
    UWORD avail_event;
} VIRTIO_USED;

typedef struct virtio_dev VIRTIO_DEV;
struct virtio_transport;

typedef struct
{
    /* A queue owns its DMA rings independently of device transport state. */
    VIRTIO_DESC  desc[VIRTIO_QUEUE_SIZE];
    VIRTIO_AVAIL avail;
    /* The used ring is the only part of this struct the device writes, so
     * it is the only part invalidate_data_cache() is ever pointed at (see
     * virtio_handle_interrupt()).  That is a pure invalidate on ARM, with
     * no clean first, so anything sharing a cache line with it loses its
     * pending CPU writes every time an interrupt arrives.  Give the used
     * ring its own aligned span, padded out to a whole number of cache
     * lines, so the driver-owned fields below -- notably pop_idx, which
     * virtio_pop_used() carries across interrupts -- can never share one
     * with it. */
    VIRTIO_USED  used __attribute__((aligned(VIRTIO_CACHE_LINE)));
    UBYTE used_pad[VIRTIO_CACHE_LINE - (sizeof(VIRTIO_USED) % VIRTIO_CACHE_LINE)];
    VIRTIO_DEV *owner;
    ULONG notify_offset;  /* PCI notification offset relative to its BAR region */
    UWORD index;
    UWORD last_used_idx;    /* completion frontier published by IRQ/poll */
    UWORD pop_idx;          /* completion frontier consumed by the driver */
    volatile BOOL done;     /* single-request completion for synchronous clients */
} __attribute__((aligned(16))) VIRTIO_QUEUE;

struct virtio_dev {
    VIRTIO_QUEUE queue0;    /* storage for the existing one-queue clients */
    VIRTIO_QUEUE *queues[VIRTIO_MAX_QUEUES];
    const struct virtio_transport *transport;
    ULONG features_low, accepted_features;
    ULONG base;             /* MMIO base address of this device's transport window */
    ULONG phys_offset;      /* physical address minus linked RAM address */
    BOOL negotiated;
    BOOL running;
#if CONF_WITH_PCI_PC
    VIRTIO_PCI_DEVICE pci;
    UWORD pci_command;
    BOOL pci_claimed;
#endif
};

/* The physical address of a RAM address, for the device to DMA to or from:
 * the address of a ring or of a buffer.  With a flat kernel the difference is
 * a constant per board (dev->phys_offset).  With a higher-half kernel it is
 * not -- the kernel's own memory is in the physical-memory window and the
 * buffers of the programs are in the pool -- so the machine converts by where
 * the address is (virt_to_phys(), bios/machine/virt-arm/virt_mmu.c). */
#if CONF_WITH_HIGHER_HALF
ULONG virt_to_phys(const void *va);
#define VIRTIO_PHYS(dev, p)     virt_to_phys(p)
#else
#define VIRTIO_PHYS(dev, p)     ((ULONG)(p) + (dev)->phys_offset)
#endif

/* Probes one virtio-mmio slot: checks magic/version/device-id, negotiates
 * VIRTIO_F_VERSION_1 only. Initialize dev to zero before first use. A
 * device object with bound queues must be reset before reuse. On success,
 * dev->phys_offset is zeroed (the caller must set it before attaching
 * queues if this board's RAM is aliased), and the device is
 * left in the FEATURES_OK state (no queue configured yet, DRIVER_OK not
 * set). Returns FALSE if the slot is empty, is a different device type,
 * or isn't version-2 virtio-mmio. */
BOOL virtio_probe(ULONG base, UWORD want_device_id, VIRTIO_DEV *dev);

/* Finds the nth device of a type on this machine's virtio-mmio bus.  This is
 * the board resource-discovery boundary: drivers do not need to duplicate the
 * virt-arm/virt-m68k MMIO map or RAM-address aliasing rules. */
BOOL virtio_find_device(UWORD want_device_id, WORD nth, VIRTIO_DEV *dev, WORD *slot);

/* Open the nth modern device using the platform transport. The required
 * low feature bits must be present. Accept the offered optional bits. */
BOOL virtio_open(UWORD type, UWORD index, ULONG required, ULONG optional, VIRTIO_DEV *dev);
/* Read byte fields or one little-endian word in a consistent config generation. */
BOOL virtio_read_device_bytes(const VIRTIO_DEV *dev, ULONG offset, UBYTE *data, UWORD length);
BOOL virtio_read_device_word(const VIRTIO_DEV *dev, ULONG offset, UWORD *value);

/* Attach queue storage before virtio_start(). Once bound, storage remains
 * owned until an acknowledged reset, even if queue enable then fails.
 * Setup and reset are serialized by the driver with its software IRQ path. */
BOOL virtio_attach_queue(VIRTIO_DEV *dev, VIRTIO_QUEUE *queue, UWORD index);
BOOL virtio_start(VIRTIO_DEV *dev);
/* True while the running device retains DRIVER_OK and permits queue I/O. */
BOOL virtio_device_healthy(const VIRTIO_DEV *dev);
/* On timeout, keep all DMA storage and its queue bindings intact. */
BOOL virtio_reset(VIRTIO_DEV *dev);
BOOL virtio_owns_queue_storage(const VIRTIO_DEV *dev);

typedef enum {
    VIRTIO_SETUP_OK,
    VIRTIO_SETUP_FAILED,
    VIRTIO_SETUP_DMA_PENDING,
} VIRTIO_SETUP_RESULT;

/* Configure the embedded queue 0 and start a single-queue device. DMA_PENDING
 * retains storage that must stay reserved until a successful reset. */
VIRTIO_SETUP_RESULT virtio_setup_queue(VIRTIO_DEV *dev);

/* Read host-advertised device feature bits 0 through 31. */
ULONG virtio_features_low(const VIRTIO_DEV *dev);

/* Translate an entire transport-accessible contiguous kernel DMA buffer. */
BOOL virtio_dma_address(const VIRTIO_DEV *dev, const void *buf, ULONG length, UQUAD *address);

/* Writes one descriptor slot (LE-encoded) using an already translated
 * DMA address. The one-queue compatibility wrapper accepts a 32-bit address. */
void virtio_desc_set(VIRTIO_DEV *dev, UWORD index, ULONG addr, ULONG len, UWORD flags, UWORD next);
BOOL virtio_queue_desc_set(VIRTIO_QUEUE *queue, UWORD index, UQUAD addr, ULONG len, UWORD flags, UWORD next);

/* Append a descriptor head the caller owns. The checked form rejects a
 * full queue, an out-of-range head or an inactive device. */
void virtio_submit(VIRTIO_DEV *dev, UWORD head_index);
BOOL virtio_queue_submit(VIRTIO_QUEUE *queue, UWORD head_index);

/* Rings the device's doorbell (QueueNotify). The checked form reports a
 * failed doorbell write without returning ownership of a submitted entry. */
void virtio_notify(VIRTIO_DEV *dev);
BOOL virtio_queue_notify(VIRTIO_QUEUE *queue);

/* Called from the board's IRQ dispatch once it has identified this device
 * as the interrupt source. Acks the device's InterruptStatus and, if the
 * used ring advanced, publishes completion for that queue. */
void virtio_handle_interrupt(VIRTIO_DEV *dev);

/* Polled equivalent of the interrupt path, for early boot before interrupts
 * are enabled and for clients which deliberately do not install an IRQ. */
void virtio_poll(VIRTIO_DEV *dev);

/* Makes a caller-owned DMA buffer visible to a device on cached ARM RAM.
 * It is a no-op on the m68k targets. */
void virtio_flush_buffer(void *start, ULONG size);
void virtio_invalidate_buffer(void *start, ULONG size);

/* Drains one not-yet-consumed used-ring entry: returns TRUE and fills
 * *out_index (the descriptor index the device completed) and *out_len
 * (bytes the device wrote/read), advancing past it; returns FALSE once
 * the caller has caught up with its published completion frontier. Call
 * this after virtio_handle_interrupt() or virtio_poll(). Unlike the done
 * flag which a single synchronous waiter clears by re-submitting,
 * this lets a caller that keeps several buffers in flight (like
 * virtio-input's eventq) drain them all in one interrupt.
 *
 * *out_index is the device-provided id verbatim (ULONG, per the virtio
 * spec's used-ring layout), not narrowed to the queue's actual index
 * range: a malformed device could set high bits that a premature
 * narrowing to UWORD would silently discard, turning an out-of-range id
 * into a plausible-looking small one and defeating a caller's bounds
 * check. Callers MUST validate *out_index against their queue size
 * themselves before using it as an array/descriptor subscript. */
BOOL virtio_pop_used(VIRTIO_DEV *dev, ULONG *out_index, ULONG *out_len);
/* True if the published completion frontier still has entries to consume. */
BOOL virtio_queue_has_used(const VIRTIO_QUEUE *queue);
BOOL virtio_queue_pop_used(VIRTIO_QUEUE *queue, ULONG *out_index, ULONG *out_len);

#endif /* VIRTIO_H */
