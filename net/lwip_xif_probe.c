/* Exercise XIF through the real wire handlers. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "lwip/netif.h"
#include "lwip/udp.h"
#include "string.h"
#include "lwip_xif.h"
#include "xif_probe.h"

#define CHECK(expr) LWIP_ASSERT("XIF lwIP fixture: " #expr, (expr))
#define XIF_TEST_UDP_PORT 41001

static const UBYTE arp_request[] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 2, 0x08, 0x06,
    0, 1, 0x08, 0, 6, 4, 0, 1, 2, 0, 0, 0, 0, 2, 192, 0, 2, 2,
    0, 0, 0, 0, 0, 0, 192, 0, 2, 1,
};

/* UDP from 2001:db8::2 port 41000 to 2001:db8::1 port 41001. */
static const UBYTE ipv6_udp[] = {
    2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x86, 0xdd,
    0x60, 0, 0, 0, 0, 12, 17, 64,
    0x20, 1, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2,
    0x20, 1, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    0xa0, 0x28, 0xa0, 0x29, 0, 12, 0xc5, 0xa4, 'X', 'I', 'F', '!',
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

static void check_adapter(BOOL native_output)
{
    ULONG id = xif_probe_adapter_register(native_output);
    struct netif *netif = configure_adapter(id);
    struct udp_pcb *socket;
    PTOS_IP_IF_CONFIG cleared = {.version = PTOS_IP_IF_VERSION, .size = sizeof(cleared), .id = id};
    unsigned received = 0;
    u8_t index = netif_get_index(netif);

    /* This packet fixture has a known unique static address. The control path
     * leaves new addresses tentative until normal duplicate detection runs. */
    netif_ip6_addr_set_state(netif, 1, IP6_ADDR_PREFERRED);
    socket = udp_new_ip_type(IPADDR_TYPE_V6);
    CHECK(socket && udp_bind(socket, IP6_ADDR_ANY, XIF_TEST_UDP_PORT) == ERR_OK);
    udp_bind_netif(socket, netif);
    udp_recv(socket, receive_udp, &received);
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
    xif_probe_config_device();
    kprintf("native XIF IPv4 and IPv6 interface configuration: PASS\r\n");
    kprintf("native XIF lwIP Ethernet ARP and IPv6 UDP: PASS\r\n");
}
