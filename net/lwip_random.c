/* Transport randomness on the serialized lwIP worker. GPL version 2 or later. */
#include "emutos.h"
#include "biosdefs.h"
#include "fpoll_kernel.h"
#include "gemerror.h"
#include "krandom.h"
#include "krandom_crypto.h"
#include "lwip_core.h"
#include "lwip_random.h"
#include "lwip/priv/tcp_priv.h"
#include "string.h"

#define EPHEMERAL_BASE 49152U
#define EPHEMERAL_MASK 16383U
#define PORT_DRAWS 16U
#define ENDPOINT_BYTES 19U

static uint8_t isn_key[BLAKE2S_HASH_BYTES];
static ULONG key_epoch;
static UQUAD previous_clock;

#if CONF_WITH_NATIVE_IP
void lwip_random_forget_isn(void)
{
    krandom_erase(isn_key, sizeof(isn_key));
    key_epoch = 0;
}
#endif

static void encode_endpoint(uint8_t *out, const ip_addr_t *address, u16_t port)
{
    if (IP_IS_V6(address)) {
        out[0] = 6;
        memcpy(out + 1, ip_2_ip6(address)->addr, 16);
    } else {
        out[0] = 4;
        memcpy(out + 1, &ip_2_ip4(address)->addr, 4);
    }
    out[17] = port >> 8;
    out[18] = port;
}

static u32_t tuple_mask(const uint8_t *key, const ip_addr_t *local, u16_t local_port,
                        const ip_addr_t *remote, u16_t remote_port)
{
    struct blake2s_state hash;
    uint8_t tuple[2 * ENDPOINT_BYTES] = { 0 };
    uint8_t digest[BLAKE2S_HASH_BYTES];
    u32_t mask;

    encode_endpoint(tuple, local, local_port);
    encode_endpoint(tuple + ENDPOINT_BYTES, remote, remote_port);
    krandom_blake2s_init(&hash, key);
    krandom_blake2s_update(&hash, tuple, sizeof(tuple));
    krandom_blake2s_final(&hash, digest);
    mask = krandom_load_le32(digest);
    krandom_erase(digest, sizeof(digest));
    return mask;
}

u32_t ptos_lwip_tcp_isn(const ip_addr_t *local, u16_t local_port,
                       const ip_addr_t *remote, u16_t remote_port)
{
    UQUAD clock;
    ULONG epoch;

    ptos_lwip_assert_core();
    epoch = krandom_epoch();
    if (epoch != key_epoch) {
        krandom_erase(isn_key, sizeof(isn_key));
        key_epoch = 0;
        if (epoch && krandom_read(isn_key, sizeof(isn_key)) == E_OK)
            key_epoch = epoch;
    }
    /* Express the monotonic 200 Hz clock in RFC 9293's four-microsecond
     * units. Order requests within one clock tick before narrowing to the
     * TCP sequence-number space.
     */
    clock = fpoll_now() * (250000UL / CLOCKS_PER_SEC);
    if (clock <= previous_clock)
        clock = previous_clock + 1;
    previous_clock = clock;
#if CONF_WITH_LWIP_LOOPBACK_TEST
    if (!key_epoch) {
        /* This profile keeps application PCBs on the isolated loopback netif. */
        if (!ip_addr_isloopback(local) || !ip_addr_isloopback(remote))
            panic("TCP ISN requested outside isolated loopback before entropy readiness");
        return (u32_t)clock;
    }
#else
    if (!key_epoch)
        panic("lwIP: TCP ISN requested before trusted entropy");
#endif
    return (u32_t)clock + tuple_mask(isn_key, local, local_port, remote, remote_port);
}

static BOOL tcp_port_used(u16_t port)
{
    const struct tcp_pcb *pcb;
    unsigned list;

    for (list = 0; list < NUM_TCP_PCB_LISTS; list++) {
        for (pcb = *tcp_pcb_lists[list]; pcb; pcb = pcb->next)
            if (pcb->local_port == port)
                return TRUE;
    }
    return FALSE;
}

static BOOL udp_port_used(u16_t port)
{
    const struct udp_pcb *pcb;

    for (pcb = udp_pcbs; pcb; pcb = pcb->next)
        if (pcb->local_port == port)
            return TRUE;
    return FALSE;
}

static u16_t available_port(const u16_t draws[PORT_DRAWS], BOOL (*used)(u16_t))
{
    unsigned i;

    for (i = 0; i < PORT_DRAWS; i++) {
        u16_t port = EPHEMERAL_BASE + (draws[i] & EPHEMERAL_MASK);

        if (!used(port))
            return port;
    }
    return 0;
}

static u16_t ephemeral_port(BOOL (*used)(u16_t))
{
    u16_t draws[PORT_DRAWS], port;

    /* The IANA range has exactly 2^14 values. Masking uniform draws retains
     * equal probability for each port. Keep lwIP's PCB-wide reservations.
     */
    if (krandom_read(draws, sizeof(draws)) != E_OK)
        return 0;
    port = available_port(draws, used);
    krandom_erase(draws, sizeof(draws));
    return port;
}

err_t lwip_tcp_bind_port(struct tcp_pcb *pcb, const ip_addr_t *ip, u16_t port)
{
    if (port)
        return tcp_bind(pcb, ip, port);
#if CONF_WITH_LWIP_LOOPBACK_TEST
    if (!krandom_ready())
        return pcb->netif_idx == netif_get_index(lwip_test_loopback()) ?
               tcp_bind(pcb, ip, 0) : ERR_RTE;
#endif
    port = ephemeral_port(tcp_port_used);
    return port ? tcp_bind(pcb, ip, port) : ERR_BUF;
}

err_t lwip_udp_bind_port(struct udp_pcb *pcb, const ip_addr_t *ip, u16_t port)
{
    if (port)
        return udp_bind(pcb, ip, port);
#if CONF_WITH_LWIP_LOOPBACK_TEST
    if (!krandom_ready())
        return pcb->netif_idx == netif_get_index(lwip_test_loopback()) ?
               udp_bind(pcb, ip, 0) : ERR_RTE;
#endif
    port = ephemeral_port(udp_port_used);
    return port ? udp_bind(pcb, ip, port) : ERR_BUF;
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
void lwip_random_probe(void)
{
    uint8_t key[BLAKE2S_HASH_BYTES];
    u16_t candidates[PORT_DRAWS] = { 0, 0, 1 };
    ip_addr_t local, remote;
    struct tcp_pcb *tcp, *tcp_reserved;
    struct udp_pcb *udp, *udp_reserved;
    unsigned i;
    u32_t first;
    BOOL secure = krandom_ready();

    for (i = 0; i < sizeof(key); i++)
        key[i] = i;
    IP_ADDR4(&local, 192, 0, 2, 1);
    IP_ADDR4(&remote, 198, 51, 100, 2);
    LWIP_ASSERT("IPv4 ISN tuple encoding", tuple_mask(key, &local, 49152, &remote, 443) == UINT32_C(0xe5ec37c9));
    IP_ADDR6_HOST(&local, 0x20010db8, 0, 0, 1);
    IP_ADDR6_HOST(&remote, 0x20010db8, 0, 0, 2);
    LWIP_ASSERT("IPv6 ISN tuple encoding", tuple_mask(key, &local, 49152, &remote, 443) == UINT32_C(0x0e6eccc8));

    IP_ADDR4(&local, 127, 0, 0, 1);
    tcp_reserved = tcp_new_ip_type(IPADDR_TYPE_V4);
    udp_reserved = udp_new_ip_type(IPADDR_TYPE_V4);
    LWIP_ASSERT("reserve ports in both protocols", tcp_reserved && udp_reserved);
    LWIP_ASSERT("reserve TCP port", tcp_bind(tcp_reserved, &local, EPHEMERAL_BASE) == ERR_OK);
    LWIP_ASSERT("reserve UDP port", udp_bind(udp_reserved, &local, EPHEMERAL_BASE) == ERR_OK);
    LWIP_ASSERT("skip occupied TCP port", available_port(candidates, tcp_port_used) == EPHEMERAL_BASE + 1);
    LWIP_ASSERT("skip occupied UDP port", available_port(candidates, udp_port_used) == EPHEMERAL_BASE + 1);
    memset(candidates, 0, sizeof(candidates));
    LWIP_ASSERT("bound exhausted TCP draw budget", !available_port(candidates, tcp_port_used));
    LWIP_ASSERT("bound exhausted UDP draw budget", !available_port(candidates, udp_port_used));

    tcp = tcp_new_ip_type(IPADDR_TYPE_V4);
    udp = udp_new_ip_type(IPADDR_TYPE_V4);
    LWIP_ASSERT("allocate ephemeral probe sockets", tcp && udp);
    if (!secure) {
        LWIP_ASSERT("refuse unseeded automatic TCP bind outside loopback",
                    lwip_tcp_bind_port(tcp, &local, 0) == ERR_RTE);
        LWIP_ASSERT("refuse unseeded automatic UDP bind outside loopback",
                    lwip_udp_bind_port(udp, &local, 0) == ERR_RTE);
    }
    tcp_bind_netif(tcp, lwip_test_loopback());
    udp_bind_netif(udp, lwip_test_loopback());
    LWIP_ASSERT("allocate distinct TCP ephemeral port",
                lwip_tcp_bind_port(tcp, &local, 0) == ERR_OK && tcp->local_port > EPHEMERAL_BASE);
    LWIP_ASSERT("allocate distinct UDP ephemeral port",
                lwip_udp_bind_port(udp, &local, 0) == ERR_OK && udp->local_port > EPHEMERAL_BASE);
    first = ptos_lwip_tcp_isn(&local, tcp->local_port, &local, 443);
    LWIP_ASSERT("advance ISN clock for an unchanged tuple",
                (int32_t)(ptos_lwip_tcp_isn(&local, tcp->local_port, &local, 443) - first) > 0);

    tcp_abort(tcp);
    tcp_abort(tcp_reserved);
    udp_remove(udp);
    udp_remove(udp_reserved);
    kprintf("native lwIP transport randomness policy: PASS\r\n");
    if (secure)
        kprintf("native lwIP trusted transport randomness: PASS\r\n");
}
#endif
