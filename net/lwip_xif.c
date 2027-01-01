/* XIF Ethernet on the scheduler-root protocol worker. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "string.h"
#include "ptos_xif_core.h"
#include "lwip/etharp.h"
#include "lwip/ethip6.h"
#include "lwip/netif.h"
#include "lwip/ip.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/ip6.h"
#include "lwip/prot/udp.h"
#include "lwip/sys.h"
#include "netif/ethernet.h"
#include "lwip_local.h"
#include "lwip_stream.h"
#include "lwip_udp.h"
#include "lwip_xif.h"

#define XIF_RX_BATCH 4
#define XIF_IPV6_LINK_LOCAL 0
#define XIF_IPV6_STATIC 1
#define IPV6_MIN_MTU 1280U

_Static_assert(LWIP_IPV6_NUM_ADDRESSES > XIF_IPV6_STATIC, "XIF needs an IPv6 static address slot");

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

#if CONF_WITH_NATIVE_IP
static struct xif_port *local_port4(const ip4_addr_t *address)
{
    struct ptos_xif_info info;
    unsigned i;

    if (!address || ip4_addr_isany(address))
        return NULL;
    for (i = 0; i < ARRAY_SIZE(ports); i++) {
        struct xif_port *port = &ports[i];

        if (port->id && netif_is_up(&port->netif) &&
            ip4_addr_eq(address, netif_ip4_addr(&port->netif)) && ptos_xif_get(port->id, &info))
            return port;
    }
    return NULL;
}

static struct xif_port *local_port6(const ip6_addr_t *address)
{
    struct ptos_xif_info info;
    unsigned i;

    if (!address || ip6_addr_isany(address))
        return NULL;
    for (i = 0; i < ARRAY_SIZE(ports); i++) {
        struct xif_port *port = &ports[i];
        s8_t index;

        if (!port->id || !netif_is_up(&port->netif))
            continue;
        index = netif_get_ip6_addr_match(&port->netif, address);
        if (index >= 0 && ip6_addr_isvalid(netif_ip6_addr_state(&port->netif, index)) &&
            ptos_xif_get(port->id, &info))
            return port;
    }
    return NULL;
}

ULONG lwip_xif_local_id4(const ip4_addr_t *address)
{
    const struct xif_port *port = local_port4(address);

    return port ? port->id : 0;
}

ULONG lwip_xif_local_id6(const ip6_addr_t *address)
{
    const struct xif_port *port = local_port6(address);

    return port ? port->id : 0;
}

struct netif *lwip_xif_route4(const ip4_addr_t *source, const ip4_addr_t *destination)
{
    struct xif_port *target = local_port4(destination);
    struct xif_port *sender = local_port4(source);

    /* A bound UDP sender must retain its source netif. For nonlocal
     * destinations only override the subnet scan when that route is live. */
    if (sender && (target || (netif_is_link_up(&sender->netif) &&
        ip4_addr_net_eq(source, destination, netif_ip4_netmask(&sender->netif)))))
        return &sender->netif;
    return target ? &target->netif : NULL;
}

struct netif *lwip_xif_route6(const ip6_addr_t *source, const ip6_addr_t *destination)
{
    struct xif_port *target = local_port6(destination);
    struct xif_port *sender = local_port6(source);

    /* The configured IPv6 static address implies a /64 on-link prefix. */
    if (sender && (target || (netif_is_link_up(&sender->netif) && ip6_addr_net_eq(source, destination))))
        return &sender->netif;
    return target ? &target->netif : NULL;
}

static err_t port_output4(struct netif *netif, struct pbuf *packet, const ip4_addr_t *destination)
{
    const struct xif_port *target = local_port4(destination);
    ip4_addr_t source;

    if (ip4_addr_isloopback(destination))
        return lwip_local_enqueue(packet, 0);
    if (target) {
        struct ip_hdr header;
        struct udp_hdr udp;

        /* UDP port 68 is reserved for XIF-scoped DHCP. Its server can share
         * an address with a local interface on a different link. */
        if (pbuf_copy_partial(packet, &header, sizeof(header), 0) != sizeof(header) ||
            IPH_PROTO(&header) != IP_PROTO_UDP ||
            pbuf_copy_partial(packet, &udp, sizeof(udp), IPH_HL_BYTES(&header)) != sizeof(udp) ||
            udp.src != lwip_htons(PTOS_DHCP4_CLIENT_PORT) || udp.dest != lwip_htons(PTOS_DHCP4_SERVER_PORT))
            return lwip_local_enqueue(packet, target->id);
    }
    if (pbuf_copy_partial(packet, &source.addr, sizeof(source.addr), offsetof(struct ip_hdr, src)) !=
        sizeof(source.addr) || ip4_addr_isloopback(&source))
        return ERR_RTE;
    return etharp_output(netif, packet, destination);
}

static err_t port_output6(struct netif *netif, struct pbuf *packet, const ip6_addr_t *destination)
{
    const struct xif_port *target = local_port6(destination);
    BOOL private_loopback = ip6_addr_isloopback(destination);

    if (private_loopback || (target && &target->netif != netif)) {
        ip6_addr_t source = {0};

        if (pbuf_copy_partial(packet, source.addr, sizeof(source.addr), offsetof(struct ip6_hdr, src)) !=
            sizeof(source.addr) || ip6_addr_islinklocal(&source))
            return ERR_RTE;
    }
    if (private_loopback)
        return lwip_local_enqueue(packet, 0);
    if (target)
        return lwip_local_enqueue(packet, target->id);
    return ethip6_output(netif, packet, destination);
}
#endif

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
#if CONF_WITH_NATIVE_IP
    netif->output = port_output4;
    netif->output_ip6 = port_output6;
#else
    netif->output = etharp_output;
    netif->output_ip6 = ethip6_output;
#endif
    netif->linkoutput = link_output;
    return ERR_OK;
}

static struct netif *find_port(ULONG id)
{
    unsigned i;

    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        if (ports[i].id == id)
            return &ports[i].netif;
    }
    return NULL;
}

#if CONF_WITH_NATIVE_IP
struct netif *lwip_xif_scope_netif(ULONG id)
{
    struct ptos_xif_info info;
    struct netif *netif;

    LWIP_ASSERT_CORE_LOCKED();
    if (!id || !ptos_xif_get(id, &info))
        return NULL;
    netif = find_port(id);
    if (!netif || !netif_is_up(netif) || netif->mtu < IPV6_MIN_MTU)
        return NULL;
    return netif;
}

ULONG lwip_xif_scope_id(unsigned zone)
{
    unsigned i;

    LWIP_ASSERT_CORE_LOCKED();
    for (i = 0; i < ARRAY_SIZE(ports); i++) {
        if (ports[i].id && netif_get_index(&ports[i].netif) == zone)
            return ports[i].id;
    }
    return 0;
}

void lwip_xif_local_input(ULONG id, struct pbuf *packet)
{
    struct netif *netif = find_port(id);
    struct ptos_xif_info info;

    if (netif && netif_is_up(netif) && ptos_xif_get(id, &info) &&
        ip_input(packet, netif) == ERR_OK)
        return;
    pbuf_free(packet);
}
#endif

static void sync_ports(void)
{
    unsigned i;

    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        struct xif_port *port = &ports[i];
        struct ptos_xif_info info;

        if (!port->id)
            continue;
        if (!ptos_xif_get(port->id, &info)) {
#if CONF_WITH_NATIVE_IP
            unsigned zone = netif_get_index(&port->netif);

            lwip_stream_retire_scope(zone);
            lwip_udp_retire_scope(zone);
#endif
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

struct netif *lwip_xif_attach(ULONG id)
{
    struct xif_port *free_port = NULL;
    struct ptos_xif_info info;
    unsigned i;

    LWIP_ASSERT_CORE_LOCKED();
    if (!ptos_xif_get(id, &info))
        return NULL;
    /* Commands can attach a replacement before the next receive pass has
     * removed the projection of the retired interface. */
    sync_ports();
    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        if (ports[i].id == id)
            return &ports[i].netif;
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

static BOOL ipv4_host(u32_t address, u32_t mask)
{
    u32_t host = address & ~mask;
    UBYTE first = lwip_ntohl(address) >> 24;

    return first && first != 127 && first < 224 &&
           (mask == UINT32_MAX || (host && host != ~mask));
}

static LONG set_config(const struct ptos_xif_info *info, const PTOS_IP_IF_CONFIG *config)
{
    struct netif *netif = find_port(info->id);
    ip4_addr_t address, mask, gateway, loopback;
    ip6_addr_t address6 = {0};
    BOOL up = (config->flags & PTOS_IP_IF_UP) != 0;
    BOOL make_default = (config->flags & PTOS_IP_IF_DEFAULT) != 0;

    if ((config->flags & ~(PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT)) || (make_default && !up))
        return EINVAL;
    memcpy(&address.addr, config->ipv4, sizeof(config->ipv4));
    memcpy(&mask.addr, config->mask, sizeof(config->mask));
    memcpy(&gateway.addr, config->gateway, sizeof(config->gateway));
    IP4_ADDR(&loopback, 127, 0, 0, 1);
    if (!address.addr) {
        if (mask.addr || gateway.addr)
            return EINVAL;
    } else if (!mask.addr || !ip4_addr_netmask_valid(mask.addr) ||
               ip4_addr_net_eq(&address, &loopback, &mask) ||
               !ipv4_host(address.addr, mask.addr)) {
        return EINVAL;
    }
    if (gateway.addr && (!ipv4_host(gateway.addr, mask.addr) ||
                         gateway.addr == address.addr || !ip4_addr_net_eq(&address, &gateway, &mask)))
        return EINVAL;
    memcpy(address6.addr, config->ipv6, sizeof(config->ipv6));
    if (!ip6_addr_isany(&address6) &&
        (info->mtu < IPV6_MIN_MTU || ip6_addr_islinklocal(&address6) ||
         ip6_addr_isloopback(&address6) || ip6_addr_ismulticast(&address6) ||
         ip6_addr_isipv4mappedipv6(&address6)))
        return EINVAL;

    if (!netif && !up && !address.addr && ip6_addr_isany(&address6))
        return E_OK;
    if (!netif)
        netif = lwip_xif_attach(info->id);
    if (!netif)
        return ENOSPC;
    if (!up) {
        ptos_xif_set_receive_enabled(info->id, FALSE);
        netif_set_down(netif);
    }
    netif_set_addr(netif, &address, &mask, &gateway);
    if (up && netif->mtu >= IPV6_MIN_MTU &&
        ip6_addr_isinvalid(netif_ip6_addr_state(netif, XIF_IPV6_LINK_LOCAL)))
        netif_create_ip6_linklocal_address(netif, 1);
    if (!ip6_addr_zoneless_eq(netif_ip6_addr(netif, XIF_IPV6_STATIC), &address6)) {
        netif_ip6_addr_set_state(netif, XIF_IPV6_STATIC, IP6_ADDR_INVALID);
        netif_ip6_addr_set(netif, XIF_IPV6_STATIC, &address6);
        if (!ip6_addr_isany(&address6))
            netif_ip6_addr_set_state(netif, XIF_IPV6_STATIC,
                LWIP_IPV6_DUP_DETECT_ATTEMPTS ? IP6_ADDR_TENTATIVE : IP6_ADDR_PREFERRED);
    }
    if (up) {
        netif_set_up(netif);
        ptos_xif_set_receive_enabled(info->id, TRUE);
    }
    if (make_default || netif_default == netif)
        netif_set_default(make_default ? netif : NULL);
    return E_OK;
}

static void get_config(const struct ptos_xif_info *info, PTOS_IP_IF_CONFIG *config)
{
    const struct netif *netif = find_port(info->id);

    memset(config, 0, sizeof(*config));
    config->version = PTOS_IP_IF_VERSION;
    config->size = sizeof(*config);
    config->id = info->id;
    config->mtu = info->mtu;
    config->unit = info->unit;
    memcpy(config->name, info->name, sizeof(config->name));
    if (info->carrier)
        config->flags |= PTOS_IP_IF_CARRIER;
    if (!netif)
        return;
    if (netif_is_up(netif))
        config->flags |= PTOS_IP_IF_UP;
    if (netif_default == netif)
        config->flags |= PTOS_IP_IF_DEFAULT;
    if (ip6_addr_isvalid(netif_ip6_addr_state(netif, XIF_IPV6_STATIC)))
        config->flags |= PTOS_IP_IF_IPV6_READY;
    memcpy(config->ipv4, &netif_ip4_addr(netif)->addr, sizeof(config->ipv4));
    memcpy(config->mask, &netif_ip4_netmask(netif)->addr, sizeof(config->mask));
    memcpy(config->gateway, &netif_ip4_gw(netif)->addr, sizeof(config->gateway));
    memcpy(config->ipv6, netif_ip6_addr(netif, XIF_IPV6_STATIC)->addr, sizeof(config->ipv6));
    memcpy(config->link_local, netif_ip6_addr(netif, XIF_IPV6_LINK_LOCAL)->addr, sizeof(config->link_local));
}

LONG lwip_xif_configure(UWORD command, PTOS_IP_IF_CONFIG *config)
{
    struct ptos_xif_info info;
    BOOL found;

    LWIP_ASSERT_CORE_LOCKED();
    if (config->version != PTOS_IP_IF_VERSION || config->size != sizeof(*config))
        return EINVAL;
    found = command == PTOS_IP_IF_NEXT ? ptos_xif_next(config->id, &info) : ptos_xif_get(config->id, &info);
    if (!found)
        return EUNDEV;
    if (command == PTOS_IP_IF_SET)
        return set_config(&info, config);
    get_config(&info, config);
    return E_OK;
}

static BOOL ethernet_has_loopback_address(const BUF *buf, unsigned length)
{
    static const UBYTE ipv6_loopback[16] = {[15] = 1};
    const UBYTE *frame = (const UBYTE *)buf->dstart;
    const UBYTE *ip;
    const unsigned type_offset = 2 * PTOS_XIF_ETH_ADDR_SIZE;
    UWORD type;

    if (length < PTOS_XIF_ETH_HEADER_SIZE)
        return FALSE;
    length -= PTOS_XIF_ETH_HEADER_SIZE;
    ip = frame + PTOS_XIF_ETH_HEADER_SIZE;
    type = ((UWORD)frame[type_offset] << 8) | frame[type_offset + 1];
    if (type == PKTYPE_IP && length >= IP_HLEN)
        return ip[offsetof(struct ip_hdr, src)] == 127 || ip[offsetof(struct ip_hdr, dest)] == 127;
    if (type == PKTYPE_IPV6 && length >= IP6_HLEN)
        return !memcmp(ip + offsetof(struct ip6_hdr, src), ipv6_loopback, sizeof(ipv6_loopback)) ||
               !memcmp(ip + offsetof(struct ip6_hdr, dest), ipv6_loopback, sizeof(ipv6_loopback));
    return FALSE;
}

static void receive(struct netif *netif, BUF *buf)
{
    struct pbuf *packet = NULL;
    u16_t length = buf->dend - buf->dstart;

    if (netif_is_up(netif) && netif_is_link_up(netif) && !ethernet_has_loopback_address(buf, length)) {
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
