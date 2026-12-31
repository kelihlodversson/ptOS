/* Exercise XIF through the real wire handlers. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "lwip_core.h"
#include "lwip/nd6.h"
#include "lwip/netif.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/ip6.h"
#include "lwip/stats.h"
#include "lwip/tcp.h"
#include "ptos_xif_core.h"
#include "lwip/udp.h"
#include "string.h"
#include "lwip_xif.h"
#include "xif_probe.h"

#define CHECK(expr) LWIP_ASSERT("XIF lwIP fixture: " #expr, (expr))
#define XIF_TEST_UDP_PORT 41001
#define XIF_TEST_TCP_PORT 41002

static const UBYTE arp_request[] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 2, 0x08, 0x06,
    0, 1, 0x08, 0, 6, 4, 0, 1, 2, 0, 0, 0, 0, 2, 192, 0, 2, 2,
    0, 0, 0, 0, 0, 0, 192, 0, 2, 1,
};

static const UBYTE ipv4_udp[] = {
    2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x08, 0x00,
    0x45, 0, 0, 28, 0, 0, 0, 0, 64, 17, 0xf6, 0xcd,
    192, 0, 2, 2, 192, 0, 2, 1, 0xa0, 0x28, 0xa0, 0x29, 0, 8, 0, 0,
};

/* UDP from 2001:db8::2 port 41000 to 2001:db8::1 port 41001. */
static const UBYTE ipv6_udp[] = {
    2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x86, 0xdd,
    0x60, 0, 0, 0, 0, 12, 17, 64,
    0x20, 1, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2,
    0x20, 1, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    0xa0, 0x28, 0xa0, 0x29, 0, 12, 0xc5, 0xa4, 'X', 'I', 'F', '!',
};

/* Valid TCP SYN from the same Ethernet peer to a wildcard port. */
static const UBYTE ipv6_syn[] = {
    0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x02, 0x86, 0xdd, 0x60, 0x00, 0x00, 0x00, 0x00, 0x14,
    0x06, 0x40, 0x20, 0x01, 0x0d, 0xb8, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x20, 0x01,
    0x0d, 0xb8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0xa0, 0x28, 0xa0, 0x2a, 0x10, 0x20,
    0x30, 0x40, 0x00, 0x00, 0x00, 0x00, 0x50, 0x02, 0x10, 0x00,
    0xc3, 0xba, 0x00, 0x00,
};

/* Unsolicited neighbor advertisement from the peer already using 2001:db8::1. */
static const UBYTE duplicate_address[] = {
    0x33, 0x33, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x86, 0xdd,
    0x60, 0, 0, 0, 0, 32, 58, 255,
    0x20, 1, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    0xff, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    136, 0, 0xf9, 0x29, 0x20, 0, 0, 0,
    0x20, 1, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    2, 1, 2, 0, 0, 0, 0, 2,
};

static void receive_udp(void *argument, struct udp_pcb *pcb, struct pbuf *packet,
                        const ip_addr_t *source, u16_t port)
{
    unsigned *count = argument;
    char copy[4];

    UNUSED(pcb);
    CHECK(IP_IS_V6(source) && port == 41000 && packet->tot_len == sizeof(copy));
    CHECK(pbuf_copy_partial(packet, copy, sizeof(copy), 0) == sizeof(copy));
    CHECK(!memcmp(copy, "XIF!", sizeof(copy)));
    (*count)++;
    pbuf_free(packet);
}

static struct netif *configure_adapter(ULONG id)
{
    PTOS_IP_IF_CONFIG request = {
        .version = PTOS_IP_IF_VERSION, .size = sizeof(request), .id = id,
        .flags = PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT,
        .ipv4 = {192, 0, 2, 1}, .mask = {255, 255, 255, 0}, .gateway = {192, 0, 2, 254},
        .ipv6 = {0x20, 1, 0x0d, 0xb8, [15] = 1},
    };
    PTOS_IP_IF_CONFIG info = {.version = PTOS_IP_IF_VERSION, .size = sizeof(info)};
    struct netif *netif;

    CHECK(lwip_xif_configure(PTOS_IP_IF_NEXT, &info) == E_OK && info.id == id);
    CHECK(info.mtu == 1500 && info.flags == PTOS_IP_IF_CARRIER);
    CHECK(lwip_xif_configure(PTOS_IP_IF_NEXT, &info) == EUNDEV);
    request.mask[2] = 0xfe;
    request.mask[3] = 0x80;
    CHECK(lwip_xif_configure(PTOS_IP_IF_SET, &request) == EINVAL);
    request.mask[2] = 255;
    request.mask[3] = 0;
    CHECK(lwip_xif_configure(PTOS_IP_IF_SET, &request) == E_OK);
    netif = lwip_xif_attach(id);
    CHECK(netif && netif_is_up(netif) && netif_is_link_up(netif) && netif_default == netif);
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &info) == E_OK);
    CHECK(info.flags == (request.flags | PTOS_IP_IF_CARRIER));
    CHECK(!memcmp(info.ipv4, request.ipv4, sizeof(info.ipv4)));
    CHECK(!memcmp(info.mask, request.mask, sizeof(info.mask)));
    CHECK(!memcmp(info.gateway, request.gateway, sizeof(info.gateway)));
    CHECK(!memcmp(info.ipv6, request.ipv6, sizeof(info.ipv6)));
    CHECK(info.link_local[0] == 0xfe && info.link_local[1] == 0x80);

    request.ipv4[3] = 99;
    request.gateway[2] = 3;
    CHECK(lwip_xif_configure(PTOS_IP_IF_SET, &request) == EINVAL);
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &info) == E_OK && info.ipv4[3] == 1);
    xif_probe_adapter_set_carrier(FALSE);
    CHECK(!lwip_xif_run() && !netif_is_link_up(netif) && netif_is_up(netif));
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &info) == E_OK && info.flags == request.flags);
    xif_probe_adapter_set_carrier(TRUE);
    CHECK(!lwip_xif_run() && netif_is_link_up(netif) && netif_is_up(netif));
    return netif;
}

static void check_duplicate_detection(ULONG id, BOOL legacy)
{
    PTOS_IP_IF_CONFIG read = {.version = PTOS_IP_IF_VERSION, .size = sizeof(read), .id = id};
    PTOS_IP_IF_CONFIG configured, cleared;
    unsigned i, solicitations;

    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &read) == E_OK);
    CHECK(!(read.flags & PTOS_IP_IF_IPV6_READY));
    configured = read;
    configured.flags &= PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT;
    cleared = configured;
    memset(cleared.ipv6, 0, sizeof(cleared.ipv6));

    /* Drive the real ND6 timer explicitly so the fixture need not wait on a
     * separate boot or task. The peer answers the first solicitation. */
    nd6_tmr();
    CHECK(xif_probe_adapter_solicitations() == 1);
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &read) == E_OK && !(read.flags & PTOS_IP_IF_IPV6_READY));
    xif_probe_adapter_input(duplicate_address, sizeof(duplicate_address), legacy);
    CHECK(!lwip_xif_run());
    for (i = 0; i <= LWIP_IPV6_DUP_DETECT_ATTEMPTS; i++)
        nd6_tmr();
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &read) == E_OK && !(read.flags & PTOS_IP_IF_IPV6_READY));
    CHECK(!memcmp(configured.ipv6, read.ipv6, sizeof(read.ipv6)));
    CHECK(xif_probe_adapter_solicitations() == 1);

    CHECK(lwip_xif_configure(PTOS_IP_IF_SET, &cleared) == E_OK);
    CHECK(lwip_xif_configure(PTOS_IP_IF_SET, &configured) == E_OK);
    solicitations = xif_probe_adapter_solicitations();
    for (i = 0; i < LWIP_IPV6_DUP_DETECT_ATTEMPTS; i++) {
        nd6_tmr();
        CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &read) == E_OK && !(read.flags & PTOS_IP_IF_IPV6_READY));
    }
    nd6_tmr();
    CHECK(xif_probe_adapter_solicitations() == solicitations + LWIP_IPV6_DUP_DETECT_ATTEMPTS);
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &read) == E_OK && (read.flags & PTOS_IP_IF_IPV6_READY));
}

static void check_replaced_projection(void)
{
    PTOS_IP_IF_CONFIG request = {
        .version = PTOS_IP_IF_VERSION, .size = sizeof(request), .flags = PTOS_IP_IF_UP,
    };
    ULONG retired;
    unsigned i;

    retired = xif_probe_projection_register(0);
    CHECK(lwip_xif_attach(retired));
    for (i = 1; i < PTOS_XIF_MAX_INTERFACES; i++)
        CHECK(lwip_xif_attach(xif_probe_projection_register(i)));
    xif_probe_projection_retire(0);
    request.id = xif_probe_projection_register(0);
    CHECK(request.id > retired);
    /* Submit SET before the receive worker would normally reclaim stale slots. */
    CHECK(lwip_xif_configure(PTOS_IP_IF_SET, &request) == E_OK);
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &request) == E_OK && request.flags == PTOS_IP_IF_UP);
    request.id = retired;
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &request) == EUNDEV);
    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++)
        xif_probe_projection_retire(i);
    CHECK(!lwip_xif_run());
}

static void check_tcp_isolation(BOOL legacy)
{
    unsigned used = MEMP_STATS_GET(used, MEMP_TCP_PCB);
    STAT_COUNTER received = lwip_stats.tcp.recv;
    STAT_COUNTER checksum_errors = lwip_stats.tcp.chkerr;
    STAT_COUNTER length_errors = lwip_stats.tcp.lenerr;
    struct tcp_pcb *pcb, *listener;

    pcb = tcp_new_ip_type(IPADDR_TYPE_V6);
    CHECK(pcb);
    tcp_bind_netif(pcb, lwip_test_loopback());
    CHECK(tcp_bind(pcb, IP6_ADDR_ANY, XIF_TEST_TCP_PORT) == ERR_OK);
    listener = tcp_listen(pcb);
    CHECK(listener);
    xif_probe_adapter_input(ipv6_syn, sizeof(ipv6_syn), legacy);
    CHECK(!lwip_xif_run());
    CHECK(lwip_stats.tcp.recv == received + 1 &&
          lwip_stats.tcp.chkerr == checksum_errors && lwip_stats.tcp.lenerr == length_errors);
    CHECK(MEMP_STATS_GET(used, MEMP_TCP_PCB) == used);
    CHECK(tcp_close(listener) == ERR_OK);
}

static void check_loopback_frame(const UBYTE *frame, unsigned length, BOOL legacy)
{
    STAT_COUNTER ipv4_received = lwip_stats.ip.recv;
    STAT_COUNTER ipv6_received = lwip_stats.ip6.recv;

    xif_probe_adapter_input(frame, length, legacy);
    CHECK(!lwip_xif_run());
    CHECK(lwip_stats.ip.recv == ipv4_received && lwip_stats.ip6.recv == ipv6_received);
}

static void check_wire_loopback_admission(BOOL legacy)
{
    static const UBYTE loop4[4] = {127, 0, 0, 1};
    static const UBYTE loop6[16] = {[15] = 1};
    UBYTE frame4[sizeof(ipv4_udp)];
    UBYTE frame6[sizeof(ipv6_udp)];

    /* Only the Ethernet admission filter may consume these frames before
     * the IP layer counts them. The remaining header checks run later. */
    memcpy(frame4, ipv4_udp, sizeof(frame4));
    memcpy(frame4 + PTOS_XIF_ETH_HEADER_SIZE + offsetof(struct ip_hdr, src), loop4, sizeof(loop4));
    check_loopback_frame(frame4, sizeof(frame4), legacy);

    memcpy(frame4, ipv4_udp, sizeof(frame4));
    memcpy(frame4 + PTOS_XIF_ETH_HEADER_SIZE + offsetof(struct ip_hdr, dest), loop4, sizeof(loop4));
    check_loopback_frame(frame4, sizeof(frame4), legacy);

    memcpy(frame6, ipv6_udp, sizeof(frame6));
    memcpy(frame6 + PTOS_XIF_ETH_HEADER_SIZE + offsetof(struct ip6_hdr, src), loop6, sizeof(loop6));
    check_loopback_frame(frame6, sizeof(frame6), legacy);

    memcpy(frame6, ipv6_udp, sizeof(frame6));
    memcpy(frame6 + PTOS_XIF_ETH_HEADER_SIZE + offsetof(struct ip6_hdr, dest), loop6, sizeof(loop6));
    check_loopback_frame(frame6, sizeof(frame6), legacy);
}

static void check_malformed_input(BOOL legacy, const unsigned *udp_delivered)
{
    UBYTE frame[sizeof(ipv6_syn)];
    unsigned length;
    unsigned packet_buffers = MEMP_STATS_GET(used, MEMP_PBUF_POOL);
    unsigned tcp_pcbs = MEMP_STATS_GET(used, MEMP_TCP_PCB);
    unsigned delivered = *udp_delivered;
    STAT_COUNTER ip4_drops = lwip_stats.ip.drop;
    STAT_COUNTER ip4_bad_checksum = lwip_stats.ip.chkerr;
    STAT_COUNTER ip6_drops = lwip_stats.ip6.drop;
    STAT_COUNTER udp_bad_checksum = lwip_stats.udp.chkerr;
    STAT_COUNTER tcp_bad_checksum = lwip_stats.tcp.chkerr;

    /* Vary the available bytes independently from the advertised lengths.
     * Each iteration must dispose of the complete buffer without delivery. */
    for (length = PTOS_XIF_ETH_HEADER_SIZE + 1; length < sizeof(ipv4_udp); length++) {
        xif_probe_adapter_input(ipv4_udp, length, legacy);
        CHECK(!lwip_xif_run() && *udp_delivered == delivered);
        CHECK(MEMP_STATS_GET(used, MEMP_PBUF_POOL) == packet_buffers);
    }
    CHECK(lwip_stats.ip.drop != ip4_drops);

    for (length = PTOS_XIF_ETH_HEADER_SIZE + 1; length < sizeof(ipv6_udp); length++) {
        xif_probe_adapter_input(ipv6_udp, length, legacy);
        CHECK(!lwip_xif_run() && *udp_delivered == delivered);
        CHECK(MEMP_STATS_GET(used, MEMP_PBUF_POOL) == packet_buffers);
    }
    CHECK(lwip_stats.ip6.drop != ip6_drops);

    memcpy(frame, ipv4_udp, sizeof(ipv4_udp));
    frame[PTOS_XIF_ETH_HEADER_SIZE + 11] ^= 1; /* IPv4 header checksum. */
    xif_probe_adapter_input(frame, sizeof(ipv4_udp), legacy);
    CHECK(!lwip_xif_run() && lwip_stats.ip.chkerr == ip4_bad_checksum + 1);

    memcpy(frame, ipv6_udp, sizeof(ipv6_udp));
    frame[PTOS_XIF_ETH_HEADER_SIZE + IP6_HLEN + 6] ^= 1; /* UDP checksum. */
    xif_probe_adapter_input(frame, sizeof(ipv6_udp), legacy);
    CHECK(!lwip_xif_run() && *udp_delivered == delivered);
    CHECK(lwip_stats.udp.chkerr == udp_bad_checksum + 1);

    memcpy(frame, ipv6_syn, sizeof(ipv6_syn));
    frame[PTOS_XIF_ETH_HEADER_SIZE + IP6_HLEN + 16] ^= 1; /* TCP checksum. */
    xif_probe_adapter_input(frame, sizeof(ipv6_syn), legacy);
    CHECK(!lwip_xif_run() && lwip_stats.tcp.chkerr == tcp_bad_checksum + 1);
    CHECK(MEMP_STATS_GET(used, MEMP_TCP_PCB) == tcp_pcbs);
    CHECK(MEMP_STATS_GET(used, MEMP_PBUF_POOL) == packet_buffers);
}

static void check_adapter(BOOL native_output)
{
    ULONG id = xif_probe_adapter_register(native_output);
    struct netif *netif = configure_adapter(id);
    struct udp_pcb *socket;
    PTOS_IP_IF_CONFIG cleared = {.version = PTOS_IP_IF_VERSION, .size = sizeof(cleared), .id = id};
    unsigned received = 0;
    u8_t index = netif_get_index(netif);

    check_duplicate_detection(id, !native_output);
    socket = udp_new_ip_type(IPADDR_TYPE_V6);
    CHECK(socket && udp_bind(socket, IP6_ADDR_ANY, XIF_TEST_UDP_PORT) == ERR_OK);
    udp_recv(socket, receive_udp, &received);
    udp_bind_netif(socket, lwip_test_loopback());
    xif_probe_adapter_input(ipv6_udp, sizeof(ipv6_udp), !native_output);
    CHECK(!lwip_xif_run() && !received);
    udp_bind_netif(socket, netif);
    check_tcp_isolation(!native_output);
    check_wire_loopback_admission(!native_output);
    check_malformed_input(!native_output, &received);
    xif_probe_adapter_input(arp_request, sizeof(arp_request), !native_output);
    xif_probe_adapter_input(ipv6_udp, sizeof(ipv6_udp), !native_output);
    CHECK(!lwip_xif_run() && received == 1 && xif_probe_adapter_replies() == 1);
    udp_remove(socket);

    CHECK(lwip_xif_configure(PTOS_IP_IF_SET, &cleared) == E_OK);
    CHECK(!netif_is_up(netif) && netif_is_link_up(netif) && !netif_default);
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &cleared) == E_OK && cleared.flags == PTOS_IP_IF_CARRIER);
    CHECK(!cleared.ipv4[0] && !cleared.ipv6[0]);
    xif_probe_adapter_retire();
    CHECK(lwip_xif_configure(PTOS_IP_IF_GET, &cleared) == EUNDEV);
    CHECK(!lwip_xif_attach(id) && !lwip_xif_run() && !netif_get_by_index(index));
}

void lwip_xif_probe(void)
{
    check_adapter(TRUE);
    check_adapter(FALSE);
    check_replaced_projection();
    xif_probe_config_device();
    kprintf("native XIF IPv4 and IPv6 interface configuration: PASS\r\n");
    kprintf("native XIF lwIP Ethernet ARP and IPv6 UDP: PASS\r\n");
    kprintf("native lwIP wildcard ingress isolation: PASS\r\n");
    kprintf("native lwIP malformed frame disposal: PASS\r\n");
}
