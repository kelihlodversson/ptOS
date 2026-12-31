/* Modern virtio Ethernet as a native XIF driver. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "ptos_xif.h"
#include "string.h"
#include "virtio_net.h"
#include "../util/virtio.h"

#define VIRTIO_NET_DEVICE 1U
#define VIRTIO_NET_PORTS 2U
#define VIRTIO_NET_F_MTU (1UL << 3)
#define VIRTIO_NET_F_MAC (1UL << 5)
#define VIRTIO_NET_F_STATUS (1UL << 16)
#define VIRTIO_NET_S_LINK_UP 1U
#define VIRTIO_NET_CFG_MAC 0U
#define VIRTIO_NET_CFG_STATUS 6U
#define VIRTIO_NET_CFG_MTU 10U
#define VIRTIO_NET_HEADER_SIZE 12U
#define VIRTIO_NET_FRAME_MAX (PTOS_XIF_ETH_HEADER_SIZE + PTOS_XIF_ETH_MTU_MAX)
#define VIRTIO_NET_RX_SIZE (VIRTIO_NET_HEADER_SIZE + VIRTIO_NET_FRAME_MAX)
#define VIRTIO_NET_RX_BATCH 4U

/* Each device-writable record occupies whole cache lines. Driver-owned
 * bookkeeping lives outside the cache lines invalidated on receive. */
struct wire_packet {
    UBYTE header[VIRTIO_NET_HEADER_SIZE];
    UBYTE frame[VIRTIO_NET_FRAME_MAX];
} __attribute__((aligned(VIRTIO_CACHE_LINE)));

struct virtio_net_port {
    struct netif interface;
    VIRTIO_DEV dev;
    VIRTIO_QUEUE rx, tx;
    struct wire_packet receive[VIRTIO_QUEUE_SIZE];
    struct wire_packet transmit[VIRTIO_QUEUE_SIZE];
    UWORD rx_posted, rx_recycle, tx_posted;
    BOOL registered, faulted, reset_pending;
};

static struct virtio_net_port ports[VIRTIO_NET_PORTS];

static BOOL link_status(const VIRTIO_DEV *dev, BOOL *carrier)
{
    UWORD status;

    if (!(dev->accepted_features & VIRTIO_NET_F_STATUS)) {
        *carrier = TRUE;
        return TRUE;
    }
    if (!virtio_read_device_word(dev, VIRTIO_NET_CFG_STATUS, &status))
        return FALSE;
    *carrier = (status & VIRTIO_NET_S_LINK_UP) != 0;
    return TRUE;
}

static BOOL read_identity(struct virtio_net_port *port)
{
    UBYTE *mac = port->interface.hwlocal.adr.bytes;
    UWORD mtu = PTOS_XIF_ETH_MTU_MAX;
    UBYTE bits = 0;
    unsigned i;

    if (!virtio_read_device_bytes(&port->dev, VIRTIO_NET_CFG_MAC, mac, PTOS_XIF_ETH_ADDR_SIZE))
        return FALSE;
    for (i = 0; i < PTOS_XIF_ETH_ADDR_SIZE; i++)
        bits |= mac[i];
    if (!bits || (mac[0] & 1U))
        return FALSE;
    if ((port->dev.accepted_features & VIRTIO_NET_F_MTU) &&
        !virtio_read_device_word(&port->dev, VIRTIO_NET_CFG_MTU, &mtu))
        return FALSE;
    port->interface.hwlocal.len = PTOS_XIF_ETH_ADDR_SIZE;
    port->interface.mtu = mtu < PTOS_XIF_ETH_MTU_MAX ? mtu : PTOS_XIF_ETH_MTU_MAX;
    return TRUE;
}

static BOOL post_receive(struct virtio_net_port *port, UWORD index)
{
    struct wire_packet *packet = &port->receive[index];
    UQUAD address;

    virtio_invalidate_buffer(packet, sizeof(*packet));
    if (!virtio_dma_address(&port->dev, packet, VIRTIO_NET_RX_SIZE, &address) ||
        !virtio_queue_desc_set(&port->rx, index, address, VIRTIO_NET_RX_SIZE, VIRTIO_DESC_F_WRITE, 0) ||
        !virtio_queue_submit(&port->rx, index))
        return FALSE;
    port->rx_posted |= (UWORD)(1U << index);
    return TRUE;
}

static BOOL recycle_receive(struct virtio_net_port *port)
{
    UWORD index;

    if (!port->rx_recycle)
        return TRUE;
    for (index = 0; index < VIRTIO_QUEUE_SIZE; index++) {
        UWORD bit = (UWORD)(1U << index);

        if (!(port->rx_recycle & bit))
            continue;
        if (!post_receive(port, index))
            return FALSE;
        port->rx_recycle &= (UWORD)~bit;
    }
    return virtio_queue_notify(&port->rx);
}

static void fault_port(struct virtio_net_port *port)
{
    port->faulted = TRUE;
    port->reset_pending = TRUE;
    ptos_xif_set_carrier(&port->interface, FALSE);
}

static long _cdecl send_frame(struct netif *nif, BUF *buf)
{
    struct virtio_net_port *port = (struct virtio_net_port *)nif;
    ULONG length = buf->dend - buf->dstart;
    ULONG bytes = VIRTIO_NET_HEADER_SIZE + length;
    UQUAD address;
    UWORD index;
    LONG result = EAGAIN;
    struct wire_packet *packet;

    if (port->faulted || !port->dev.running) {
        result = EUNDEV;
    } else if (!virtio_device_healthy(&port->dev)) {
        fault_port(port);
        result = EUNDEV;
    } else if (length < PTOS_XIF_ETH_HEADER_SIZE || length > PTOS_XIF_ETH_HEADER_SIZE + nif->mtu) {
        result = EMSGSIZE;
    } else {
        for (index = 0; index < VIRTIO_QUEUE_SIZE; index++) {
            if (port->tx_posted & (1U << index))
                continue;
            packet = &port->transmit[index];
            memset(packet->header, 0, sizeof(packet->header));
            memcpy(packet->frame, buf->dstart, length);
            virtio_flush_buffer(packet, bytes);
            if (!virtio_dma_address(&port->dev, packet, bytes, &address) ||
                !virtio_queue_desc_set(&port->tx, index, address, bytes, 0, 0) ||
                !virtio_queue_submit(&port->tx, index)) {
                fault_port(port);
                result = EGENRL;
                break;
            }
            port->tx_posted |= (UWORD)(1U << index);
            if (virtio_queue_notify(&port->tx))
                result = E_OK;
            else {
                fault_port(port);
                result = EGENRL;
            }
            break;
        }
    }
    buf_deref(buf, BUF_NORMAL);
    return result;
}

static void receive_frame(struct virtio_net_port *port, UWORD index, ULONG length)
{
    struct wire_packet *packet = &port->receive[index];
    BUF *buf;

    if (length < VIRTIO_NET_HEADER_SIZE + PTOS_XIF_ETH_HEADER_SIZE ||
        length > VIRTIO_NET_HEADER_SIZE + PTOS_XIF_ETH_HEADER_SIZE + port->interface.mtu)
        return;
    virtio_invalidate_buffer(packet, sizeof(*packet));
    if (packet->header[0] || packet->header[1])
        return;                 /* no checksum, mergeable-buffer or segmentation features */

    length -= VIRTIO_NET_HEADER_SIZE;
    buf = buf_alloc(length, 0, BUF_NORMAL);
    if (!buf)
        return;
    memcpy(buf->dstart, packet->frame, length);
    buf->dend += length;
    ptos_xif_input_frame(&port->interface, buf);
}

static BOOL poll_port(struct virtio_net_port *port)
{
    ULONG index, length;
    unsigned received = 0;
    BOOL carrier;

    if (!virtio_device_healthy(&port->dev))
        goto failed;
    if (!link_status(&port->dev, &carrier))
        carrier = FALSE;
    ptos_xif_set_carrier(&port->interface, carrier);
    virtio_poll(&port->dev);
    while (virtio_queue_pop_used(&port->tx, &index, &length)) {
        if (index >= VIRTIO_QUEUE_SIZE || !(port->tx_posted & (1U << index)))
            goto failed;
        port->tx_posted &= (UWORD)~(1U << index);
    }
    while (received < VIRTIO_NET_RX_BATCH && virtio_queue_pop_used(&port->rx, &index, &length)) {
        UWORD bit;

        if (index >= VIRTIO_QUEUE_SIZE || !(port->rx_posted & (1U << index)))
            goto failed;
        bit = (UWORD)(1U << index);
        port->rx_posted &= (UWORD)~bit;
        port->rx_recycle |= bit;
        if (carrier)
            receive_frame(port, (UWORD)index, length);
        received++;
    }
    /* A head must stay retired until every published completion has been
     * checked, including when a batch ends partway through that frontier. */
    if (virtio_queue_has_used(&port->rx))
        return TRUE;
    if (!recycle_receive(port))
        goto failed;
    return received == VIRTIO_NET_RX_BATCH;

failed:
    fault_port(port);
    return FALSE;
}

BOOL virtio_net_stop(UWORD index)
{
    struct virtio_net_port *port;
    BOOL was_running;

    if (index >= VIRTIO_NET_PORTS)
        return FALSE;
    port = &ports[index];
    was_running = port->dev.running;
    port->faulted = TRUE;
    port->reset_pending = FALSE;
    if (port->registered)
        ptos_xif_set_carrier(&port->interface, FALSE);
    if (port->dev.transport && !virtio_reset(&port->dev)) {
        /* Retry once from the root while keeping this interface offline. */
        port->reset_pending = was_running;
        return FALSE;
    }
    if (port->registered && !if_deregister(&port->interface))
        return FALSE;
    port->registered = FALSE;
    port->faulted = FALSE;
    port->reset_pending = FALSE;
    port->rx_posted = 0;
    port->rx_recycle = 0;
    port->tx_posted = 0;
    return TRUE;
}

ULONG virtio_net_start(UWORD index)
{
    static const struct ptos_xif_extensions extensions = {
        .version = PTOS_XIF_EXT_VERSION,
        .size = sizeof(extensions),
        .capabilities = PTOS_XIF_EXT_TX_FRAME,
        .output_frame = send_frame,
    };
    struct virtio_net_port *port;
    BOOL carrier;
    UWORD i;

    if (index >= VIRTIO_NET_PORTS)
        return 0;
    port = &ports[index];
    if (port->registered)
        return 0;
    if (port->faulted && !virtio_net_stop(index))
        return 0;
    if (virtio_owns_queue_storage(&port->dev))
        return 0;
    if (!virtio_open(VIRTIO_NET_DEVICE, index, VIRTIO_NET_F_MAC, VIRTIO_NET_F_STATUS | VIRTIO_NET_F_MTU, &port->dev))
        goto failed;
    if (!read_identity(port) || !link_status(&port->dev, &carrier) ||
        !virtio_attach_queue(&port->dev, &port->rx, 0) ||
        !virtio_attach_queue(&port->dev, &port->tx, 1) ||
        !virtio_start(&port->dev))
        goto failed;
    for (i = 0; i < VIRTIO_QUEUE_SIZE; i++) {
        if (!post_receive(port, i))
            goto failed;
    }
    if (!virtio_queue_notify(&port->rx))
        goto failed;

    strcpy(port->interface.name, "vnet");
    port->interface.unit = index;
    port->interface.hwtype = HWTYPE_ETH;
    port->interface.rcv.maxqlen = VIRTIO_QUEUE_SIZE;
    if (ptos_xif_register(&port->interface, &extensions) != E_OK)
        goto failed;
    port->registered = TRUE;
    ptos_xif_set_carrier(&port->interface, carrier);
    return ptos_xif_id(&port->interface);

failed:
    virtio_net_stop(index);
    return 0;
}

BOOL virtio_net_poll(void)
{
    UWORD index;
    BOOL pending = FALSE;

    for (index = 0; index < VIRTIO_NET_PORTS; index++) {
        struct virtio_net_port *port = &ports[index];

        if (port->registered && !port->faulted && port->dev.running)
            pending |= poll_port(port);
        if (port->reset_pending)
            virtio_net_stop(index);
    }
    return pending;
}

unsigned virtio_net_start_all(void)
{
    unsigned count = 0;
    UWORD index;

    for (index = 0; index < VIRTIO_NET_PORTS; index++)
        if (virtio_net_start(index))
            count++;
    return count;
}

BOOL virtio_net_stop_all(void)
{
    UWORD index;
    BOOL stopped = TRUE;

    for (index = 0; index < VIRTIO_NET_PORTS; index++) {
        /* Shutdown has no subsequent worker pass to finish a reset. */
        if (!virtio_net_stop(index) && !virtio_net_stop(index))
            stopped = FALSE;
    }
    return stopped;
}
