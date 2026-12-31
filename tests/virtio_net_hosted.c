/* Test virtio-net reset ownership and receive validation.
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
static unsigned received;
static ULONG expected_frame_length;
static char frame_data[VIRTIO_NET_FRAME_MAX];
static BUF receive_buffer;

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

static void ack_interrupt(VIRTIO_DEV *dev)
{
    CHECK(dev == &ports[0].dev && !(device_status & VIRTIO_STATUS_NEEDS_RESET));
}

static const struct virtio_transport transport = {
    .read_status = read_status,
    .write_status = write_status,
    .dma_address = unexpected_dma,
    .ack_interrupt = ack_interrupt,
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
    CHECK(expected_frame_length && length == expected_frame_length);
    CHECK(length <= sizeof(frame_data) && !reserve && mode == BUF_NORMAL);
    CHECK(!receive_buffer.dstart);
    receive_buffer.dstart = receive_buffer.dend = frame_data;
    return &receive_buffer;
}

LONG ptos_xif_input_frame(struct netif *nif, BUF *buf)
{
    CHECK(nif == &ports[0].interface && buf == &receive_buffer);
    CHECK(buf->dstart == frame_data && buf->dend == frame_data + expected_frame_length);
    CHECK(!memcmp(frame_data, ports[0].receive[0].frame, expected_frame_length));
    receive_buffer.dstart = receive_buffer.dend = NULL;
    received++;
    return E_OK;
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

static void check_receive_validation(struct virtio_net_port *port)
{
    struct wire_packet *packet = &port->receive[0];
    ULONG minimum = VIRTIO_NET_HEADER_SIZE + PTOS_XIF_ETH_HEADER_SIZE;
    ULONG maximum = minimum + 1400;

    port->interface.mtu = 1400;
    receive_frame(port, 0, VIRTIO_NET_HEADER_SIZE - 1);
    receive_frame(port, 0, minimum - 1);
    receive_frame(port, 0, maximum + 1);
    receive_frame(port, 0, VIRTIO_NET_RX_SIZE + 1);
    packet->header[0] = 1;      /* VIRTIO_NET_HDR_F_NEEDS_CSUM */
    receive_frame(port, 0, minimum);
    packet->header[0] = 0;
    packet->header[1] = 1;      /* VIRTIO_NET_HDR_GSO_TCPV4 */
    receive_frame(port, 0, minimum);
    packet->header[1] = 0;
    CHECK(!received);

    /* Both valid bounds hand XIF the complete frame without its device header. */
    memset(packet->frame, 0x5a, sizeof(packet->frame));
    expected_frame_length = minimum - VIRTIO_NET_HEADER_SIZE;
    receive_frame(port, 0, minimum);
    expected_frame_length = maximum - VIRTIO_NET_HEADER_SIZE;
    receive_frame(port, 0, maximum);
    CHECK(received == 2 && !receive_buffer.dstart);
    expected_frame_length = 0;
}

static void check_duplicate_completion(struct virtio_net_port *port)
{
    unsigned i, before = reset_requests;

    seed_running_port(port);
    port->rx_posted = (1U << VIRTIO_QUEUE_SIZE) - 1U;
    port->rx.avail.idx = cpu2le16(VIRTIO_QUEUE_SIZE);
    for (i = 0; i < VIRTIO_NET_RX_BATCH; i++)
        port->rx.used.ring[i].id = cpu2le32(i);
    port->rx.used.ring[i].id = cpu2le32(0);
    port->rx.used.idx = cpu2le16(i + 1);

    CHECK(virtio_net_poll() && port->rx.pop_idx == VIRTIO_NET_RX_BATCH);
    CHECK(le2cpu16(port->rx.avail.idx) == VIRTIO_QUEUE_SIZE && reset_requests == before);
    CHECK(!virtio_net_poll() && port->rx.pop_idx == VIRTIO_NET_RX_BATCH + 1);
    CHECK(le2cpu16(port->rx.avail.idx) == VIRTIO_QUEUE_SIZE && reset_requests == before + 1);
    CHECK(port->registered && port->faulted && !carrier && virtio_owns_queue_storage(&port->dev));
    acknowledge_reset = TRUE;
    CHECK(!virtio_net_poll());
    check_detached(port);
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
    check_receive_validation(port);
    check_duplicate_completion(port);
    puts("virtio-net receive length, header and completion validation: PASS");
    return 0;
}
