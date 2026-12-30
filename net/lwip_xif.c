/* XIF Ethernet on the scheduler-root protocol worker. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "string.h"
#include "ptos_xif_core.h"
#include "lwip/etharp.h"
#include "lwip/ethip6.h"
#include "lwip/netif.h"
#include "lwip/sys.h"
#include "netif/ethernet.h"
#include "lwip_xif.h"

#define XIF_RX_BATCH 4

_Static_assert(ETH_PAD_SIZE == 0, "XIF uses unpadded lwIP Ethernet pbufs");

/* Private protocol projections of registry IDs. There are no driver pointers here. */
struct xif_port {
    ULONG id;
    struct netif netif;
};

static struct xif_port ports[PTOS_XIF_MAX_INTERFACES];
static unsigned attached, receive_cursor;

static err_t link_output(struct netif *netif, struct pbuf *packet)
{
    const struct xif_port *port = netif->state;
    BUF *buf;
    LONG result;

    LWIP_ASSERT_CORE_LOCKED();
    if (packet->tot_len > PTOS_XIF_ETH_HEADER_SIZE + netif->mtu)
        return ERR_BUF;
    buf = buf_alloc(packet->tot_len, 0, BUF_NORMAL);
    if (!buf)
        return ERR_MEM;
    if (pbuf_copy_partial(packet, buf->dstart, packet->tot_len, 0) != packet->tot_len) {
        buf_deref(buf, BUF_NORMAL);
        return ERR_BUF;
    }
    buf->dend += packet->tot_len;
    result = ptos_xif_send_frame(port->id, buf);
    if (result == E_OK)
        return ERR_OK;
    return result == ENSMEM || result == EAGAIN ? ERR_MEM : ERR_IF;
}

static err_t port_init(struct netif *netif)
{
    const struct xif_port *port = netif->state;
    struct ptos_xif_info info;

    if (!ptos_xif_get(port->id, &info))
        return ERR_IF;
    netif->name[0] = 'x';
    netif->name[1] = 'f';
    netif->mtu = info.mtu;
    netif->hwaddr_len = sizeof(info.address);
    memcpy(netif->hwaddr, info.address, sizeof(info.address));
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHERNET | NETIF_FLAG_ETHARP |
                   NETIF_FLAG_IGMP | NETIF_FLAG_MLD6;
    if (info.carrier)
        netif->flags |= NETIF_FLAG_LINK_UP;
    netif->output = etharp_output;
    netif->output_ip6 = ethip6_output;
    netif->linkoutput = link_output;
    return ERR_OK;
}

struct netif *lwip_xif_attach(ULONG id)
{
    struct xif_port *free_port = NULL;
    unsigned i;

    LWIP_ASSERT_CORE_LOCKED();
    if (!id)
        return NULL;
    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        if (ports[i].id == id) {
            struct ptos_xif_info info;

            return ptos_xif_get(id, &info) ? &ports[i].netif : NULL;
        }
        if (!ports[i].id && !free_port)
            free_port = &ports[i];
    }
    if (!free_port)
        return NULL;
    free_port->id = id;
    if (!netif_add_noaddr(&free_port->netif, free_port, port_init, ethernet_input)) {
        memset(free_port, 0, sizeof(*free_port));
        return NULL;
    }
    attached++;
    return &free_port->netif;
}

static void sync_ports(void)
{
    unsigned i;

    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        struct xif_port *port = &ports[i];
        struct ptos_xif_info info;

        if (!port->id)
            continue;
        if (!ptos_xif_get(port->id, &info)) {
            netif_remove(&port->netif);
            memset(port, 0, sizeof(*port));
            attached--;
        } else if (info.carrier) {
            netif_set_link_up(&port->netif);
        } else {
            netif_set_link_down(&port->netif);
        }
    }
}

static void receive(struct netif *netif, BUF *buf)
{
    struct pbuf *packet = NULL;
    u16_t length = buf->dend - buf->dstart;

    if (netif_is_up(netif) && netif_is_link_up(netif)) {
        packet = pbuf_alloc(PBUF_RAW, length, PBUF_POOL);
        if (packet && pbuf_take(packet, buf->dstart, length) != ERR_OK) {
            pbuf_free(packet);
            packet = NULL;
        }
    }
    buf_deref(buf, BUF_NORMAL);
    if (packet && netif->input(packet, netif) != ERR_OK)
        pbuf_free(packet);
}

static BOOL receive_one(void)
{
    unsigned i;

    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        struct xif_port *port = &ports[receive_cursor];
        BUF *buf = port->id ? ptos_xif_recv(port->id) : NULL;

        receive_cursor = (receive_cursor + 1) % PTOS_XIF_MAX_INTERFACES;
        if (buf) {
            receive(&port->netif, buf);
            return TRUE;
        }
    }
    return FALSE;
}

BOOL lwip_xif_run(void)
{
    unsigned work = XIF_RX_BATCH;

    LWIP_ASSERT_CORE_LOCKED();
    if (!attached)
        return FALSE;
    sync_ports();
    while (work--) {
        if (!receive_one())
            return FALSE;
    }
    return TRUE;
}
