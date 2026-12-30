/* Exercise XIF through the real wire handlers. GPL version 2 or later. */
#include "emutos.h"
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

static void check_adapter(BOOL native_output)
{
    ULONG id = xif_probe_adapter_register(native_output);
    struct netif *netif = lwip_xif_attach(id);
    struct udp_pcb *socket;
    ip4_addr_t address, mask;
    ip6_addr_t address6;
    unsigned received = 0;
    u8_t index;

    CHECK(netif && netif_is_link_up(netif) && lwip_xif_attach(id) == netif);
    IP4_ADDR(&address, 192, 0, 2, 1);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    netif_set_addr(netif, &address, &mask, NULL);
    CHECK(ip6addr_aton("2001:db8::1", &address6));
    netif_ip6_addr_set(netif, 0, &address6);
    netif_ip6_addr_set_state(netif, 0, IP6_ADDR_PREFERRED);
    netif_set_up(netif);
    index = netif_get_index(netif);

    socket = udp_new_ip_type(IPADDR_TYPE_V6);
    CHECK(socket && udp_bind(socket, IP6_ADDR_ANY, XIF_TEST_UDP_PORT) == ERR_OK);
    udp_bind_netif(socket, netif);
    udp_recv(socket, receive_udp, &received);
    xif_probe_adapter_input(arp_request, sizeof(arp_request), !native_output);
    xif_probe_adapter_input(ipv6_udp, sizeof(ipv6_udp), !native_output);
    CHECK(!lwip_xif_run() && received == 1 && xif_probe_adapter_replies() == 1);
    udp_remove(socket);

    xif_probe_adapter_retire();
    CHECK(!lwip_xif_attach(id) && !lwip_xif_run() && !netif_get_by_index(index));
}

void lwip_xif_probe(void)
{
    check_adapter(TRUE);
    check_adapter(FALSE);
    kprintf("native XIF lwIP Ethernet ARP and IPv6 UDP: PASS\r\n");
}
