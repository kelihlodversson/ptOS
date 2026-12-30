/* Test XIF offline transitions with the real shared virtio reset protocol.
 * GPL version 2 or later. */
#include <stdio.h>
#include <stdlib.h>
#include "../net/virtio_net.c"
/* The host libc also supplies an endian.h. Compile the ring code with
 * the kernel's endian helpers, as in the firmware build. */
#undef BYTE_ORDER
#undef LITTLE_ENDIAN
#undef BIG_ENDIAN
#undef ENDIAN_H
#include "../include/endian.h"
#include "../util/virtio.c"

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "virtio-net:%d: %s\n", __LINE__, #expr); \
        abort(); \
    } \
} while (0)

static BOOL carrier, acknowledge_reset;
static UBYTE device_status;
static unsigned reset_requests, detachments, released;

static UBYTE read_status(const VIRTIO_DEV *dev)
{
    CHECK(dev == &ports[0].dev);
    return device_status;
}

static BOOL write_status(VIRTIO_DEV *dev, UBYTE status)
{
    CHECK(dev == &ports[0].dev && !status && !carrier);
    reset_requests++;
    if (acknowledge_reset)
        device_status = 0;
    return TRUE;
}

static BOOL unexpected_dma(const VIRTIO_DEV *dev, const void *buf, ULONG length, UQUAD *address)
{
    UNUSED(dev);
    UNUSED(buf);
    UNUSED(length);
    UNUSED(address);
    abort();
}

static void unexpected_poll(VIRTIO_DEV *dev)
{
    UNUSED(dev);
    abort();
}

static const struct virtio_transport transport = {
    .read_status = read_status,
    .write_status = write_status,
    .dma_address = unexpected_dma,
    .ack_interrupt = unexpected_poll,
};

BOOL ptos_xif_set_carrier(const struct netif *nif, BOOL enabled)
{
    CHECK(nif == &ports[0].interface);
    carrier = enabled;
    return TRUE;
}

long _cdecl if_deregister(struct netif *nif)
{
    CHECK(nif == &ports[0].interface && !carrier && !device_status);
    CHECK(!virtio_owns_queue_storage(&ports[0].dev));
    detachments++;
    return 1;
}

void _cdecl buf_deref(BUF *buf, short mode)
{
    CHECK(buf && mode == BUF_NORMAL);
    released++;
}

BUF *_cdecl buf_alloc(unsigned long length, unsigned long reserve, short mode)
{
    UNUSED(length);
    UNUSED(reserve);
    UNUSED(mode);
    abort();
}

LONG ptos_xif_input_frame(struct netif *nif, BUF *buf)
{
    UNUSED(nif);
    UNUSED(buf);
    abort();
}

static void seed_running_port(struct virtio_net_port *port)
{
    CHECK(!port->registered && !virtio_owns_queue_storage(&port->dev));
    device_status = VIRTIO_READY_STATUS | VIRTIO_STATUS_DRIVER_OK;
    acknowledge_reset = FALSE;
    carrier = TRUE;
    port->registered = TRUE;
    port->interface.mtu = PTOS_XIF_ETH_MTU_MAX;
    port->dev.running = TRUE;
    port->dev.negotiated = TRUE;
    port->dev.transport = &transport;
    port->dev.queues[0] = &port->rx;
    port->dev.queues[1] = &port->tx;
    port->rx.owner = port->tx.owner = &port->dev;
    port->rx_posted = port->tx_posted = 1;
}

static void check_quiesced(const struct virtio_net_port *port)
{
    CHECK(!carrier && port->registered && port->faulted && !port->dev.running);
    CHECK(port->dev.queues[0] == &port->rx && port->rx.owner == &port->dev);
    CHECK(port->dev.queues[1] == &port->tx && port->tx.owner == &port->dev);
    CHECK(port->rx_posted == 1 && port->tx_posted == 1);
}

static void check_detached(const struct virtio_net_port *port)
{
    CHECK(!carrier && !port->registered && !port->faulted && !port->reset_pending);
    CHECK(!virtio_owns_queue_storage(&port->dev) && !port->rx.owner && !port->tx.owner);
    CHECK(!port->rx_posted && !port->tx_posted);
}

int main(void)
{
    struct virtio_net_port *port = &ports[0];
    char frame[60] = { 0 };
    BUF buf = { .dstart = frame, .dend = frame + sizeof(frame) };

    seed_running_port(port);
    CHECK(!virtio_net_stop(0) && port->reset_pending && reset_requests == 1);
    check_quiesced(port);
    CHECK(!virtio_net_poll() && !port->reset_pending && reset_requests == 2);
    check_quiesced(port);
    CHECK(!virtio_net_poll() && reset_requests == 2 && !detachments);
    acknowledge_reset = TRUE;
    CHECK(virtio_net_stop(0) && reset_requests == 3 && detachments == 1);
    check_detached(port);

    seed_running_port(port);
    device_status |= VIRTIO_STATUS_NEEDS_RESET;
    CHECK(!virtio_net_poll() && port->reset_pending && reset_requests == 4);
    check_quiesced(port);
    acknowledge_reset = TRUE;
    CHECK(!virtio_net_poll() && reset_requests == 5 && detachments == 2);
    check_detached(port);

    seed_running_port(port);
    device_status |= VIRTIO_STATUS_NEEDS_RESET;
    CHECK(send_frame(&port->interface, &buf) == EUNDEV);
    CHECK(!carrier && port->faulted && port->reset_pending && released == 1);
    CHECK(reset_requests == 5 && detachments == 2);
    CHECK(!virtio_net_poll() && port->reset_pending && reset_requests == 6);
    check_quiesced(port);
    acknowledge_reset = TRUE;
    CHECK(!virtio_net_poll() && reset_requests == 7 && detachments == 3);
    check_detached(port);

    puts("virtio-net timeout, bounded retry, and device-requested reset: PASS");
    return 0;
}
