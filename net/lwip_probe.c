/* Isolated IPv4/IPv6 packet, timer and resource checks. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "string.h"
#include "lwip/netif.h"
#include "lwip/sys.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "lwip/udp.h"
#include "lwip_commands.h"
#include "lwip_core.h"
#include "lwip_random.h"
#include "lwip_probe.h"

#define UDP_PORT 40218
#define TCP_PORT 40219
#define WRAP_TIMEOUT_MS 125
#define TEST_TIMEOUT_MS 5000
#define EXPECTED_FIRST_BATCH 4U
#define PROBE_COMMANDS 8U
#define PROBE_RESULT_BASE 100U

typedef struct {
    ip_addr_t address;
    struct udp_pcb *udp;
    struct tcp_pcb *listener, *client, *server;
    unsigned received;
    BOOL delivered;
} LOOP_PROBE;

static LOOP_PROBE v4, v6;
static unsigned initial_packets;
static u32_t start_time;
static BOOL after_wrap, started_tcp, interleaved, commands_verified;
static unsigned next_command;
static const char payload[] = "ptOS lwIP loopback";

static void check_payload(const struct pbuf *packet)
{
    char copy[sizeof(payload)];

    LWIP_ASSERT("test payload length", packet->tot_len == sizeof(copy));
    LWIP_ASSERT("test payload copy", pbuf_copy_partial(packet, copy, sizeof(copy), 0) == sizeof(copy));
    LWIP_ASSERT("test payload contents", !memcmp(copy, payload, sizeof(copy)));
}

static void udp_receive_probe(void *arg, struct udp_pcb *pcb, struct pbuf *packet,
                              const ip_addr_t *address, u16_t port)
{
    LOOP_PROBE *probe = arg;

    LWIP_ASSERT("UDP loopback endpoint", pcb == probe->udp && ip_addr_cmp(address, &probe->address)
                                         && port == UDP_PORT);
    check_payload(packet);
    probe->received++;
    pbuf_free(packet);
}

static err_t udp_send_probe(LOOP_PROBE *probe)
{
    struct pbuf *packet = pbuf_alloc(PBUF_TRANSPORT, sizeof(payload), PBUF_RAM);
    err_t error;

    LWIP_ASSERT("allocate UDP test packet", packet != NULL);
    LWIP_ASSERT("write UDP test packet", pbuf_take(packet, payload, sizeof(payload)) == ERR_OK);
    error = udp_sendto(probe->udp, packet, &probe->address, UDP_PORT);
    pbuf_free(packet);
    return error;
}

static void udp_prepare(LOOP_PROBE *probe, u8_t type)
{
    ip_addr_set_loopback(type == IPADDR_TYPE_V6, &probe->address);
    probe->udp = udp_new_ip_type(type);
    LWIP_ASSERT("allocate UDP test PCB", probe->udp != NULL);
    LWIP_ASSERT("bind UDP test PCB", udp_bind(probe->udp, &probe->address, UDP_PORT) == ERR_OK);
    udp_recv(probe->udp, udp_receive_probe, probe);
}

static err_t tcp_receive_probe(void *arg, struct tcp_pcb *pcb, struct pbuf *packet, err_t error)
{
    LOOP_PROBE *probe = arg;

    LWIP_ASSERT("TCP loopback endpoint", pcb == probe->server && error == ERR_OK);
    if (packet) {
        check_payload(packet);
        probe->delivered = TRUE;
        tcp_recved(pcb, packet->tot_len);
        pbuf_free(packet);
    }
    return ERR_OK;
}

static err_t tcp_accept_probe(void *arg, struct tcp_pcb *pcb, err_t error)
{
    LOOP_PROBE *probe = arg;

    LWIP_ASSERT("accept loopback connection", error == ERR_OK && pcb && !probe->server);
    LWIP_ASSERT("TCP loopback peer", ip_addr_cmp(&pcb->remote_ip, &probe->address));
    probe->server = pcb;
    tcp_arg(pcb, probe);
    tcp_recv(pcb, tcp_receive_probe);
    return ERR_OK;
}

static err_t tcp_connected_probe(void *arg, struct tcp_pcb *pcb, err_t error)
{
    const LOOP_PROBE *probe = arg;

    LWIP_ASSERT("TCP loopback connected", error == ERR_OK && probe->client == pcb);
    LWIP_ASSERT("stage TCP test payload", tcp_write(pcb, payload, sizeof(payload), TCP_WRITE_FLAG_COPY) == ERR_OK);
    LWIP_ASSERT("send TCP test payload", tcp_output(pcb) == ERR_OK);
    return ERR_OK;
}

static void tcp_prepare(LOOP_PROBE *probe)
{
    u8_t type = IP_GET_TYPE(&probe->address);
    struct tcp_pcb *bound = tcp_new_ip_type(type);

    LWIP_ASSERT("allocate TCP test listener", bound != NULL);
    tcp_bind_netif(bound, lwip_test_loopback());
    LWIP_ASSERT("bind TCP test listener", tcp_bind(bound, &probe->address, TCP_PORT) == ERR_OK);
    probe->listener = tcp_listen(bound);
    LWIP_ASSERT("listen TCP test PCB", probe->listener != NULL);
    tcp_arg(probe->listener, probe);
    tcp_accept(probe->listener, tcp_accept_probe);
    probe->client = tcp_new_ip_type(type);
    LWIP_ASSERT("allocate TCP test client", probe->client != NULL);
    tcp_bind_netif(probe->client, lwip_test_loopback());
    LWIP_ASSERT("bind TCP test client port",
                lwip_tcp_bind_port(probe->client, &probe->address, 0) == ERR_OK);
    tcp_arg(probe->client, probe);
    LWIP_ASSERT("connect TCP test PCB", tcp_connect(probe->client, &probe->address, TCP_PORT,
                                                   tcp_connected_probe) == ERR_OK);
}

static void probe_timeout(void *arg)
{
    u32_t now = sys_now();

    LWIP_UNUSED_ARG(arg);
    LWIP_ASSERT("loopback timer crosses clock wrap", now < start_time && now - start_time >= WRAP_TIMEOUT_MS);
    after_wrap = TRUE;
}

static void probe_deadline(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    LWIP_ASSERT("loopback qualification did not finish", FALSE);
}

void lwip_probe_arm_timers(void)
{
    start_time = sys_now();
    sys_timeout(WRAP_TIMEOUT_MS, probe_timeout, NULL);
    sys_timeout(TEST_TIMEOUT_MS, probe_deadline, NULL);
}

BOOL lwip_probe_check_timeouts(BOOL after_idle)
{
    BOOL already_wrapped = after_wrap;

    sys_check_timeouts();
    if (!already_wrapped && after_wrap)
        LWIP_ASSERT("wrap timeout must run on the first worker pass after scheduler idle", after_idle);
    return after_wrap;
}

void lwip_probe_start(struct netif *loop, unsigned queue_limit)
{
    struct pbuf *pool[PBUF_POOL_SIZE];
    unsigned i;

    LWIP_ASSERT("isolated loopback has just one interface", netif_list == loop && !loop->next);
    LWIP_ASSERT("loopback name lookup", netif_find("lo0") == loop);
    udp_prepare(&v4, IPADDR_TYPE_V4);
    udp_prepare(&v6, IPADDR_TYPE_V6);
    for (i = 0; i < PBUF_POOL_SIZE; i++) {
        pool[i] = pbuf_alloc(PBUF_RAW, 1, PBUF_POOL);
        LWIP_ASSERT("allocate each bounded pool entry", pool[i] != NULL);
    }
    LWIP_ASSERT("packet pool exhaustion is bounded", !pbuf_alloc(PBUF_RAW, 1, PBUF_POOL));
    /* The send uses the heap. With an empty queue, the packet-pool clone
     * must fail before it changes queue ownership. */
    LWIP_ASSERT("reject packet when the clone pool is exhausted", udp_send_probe(&v4) == ERR_MEM);
    while (i)
        pbuf_free(pool[--i]);

    initial_packets = queue_limit;
    for (i = 0; i < initial_packets; i++)
        LWIP_ASSERT("fill loopback packet queue", udp_send_probe(&v4) == ERR_OK);
    LWIP_ASSERT("reject packet when queue is full", udp_send_probe(&v4) == ERR_MEM);
}

void lwip_probe_observe_thread(unsigned queued)
{
    /* Run on the resumed THREAD's stack, outside the lwIP owner. Other
     * protocol work cannot replenish the queue until these UDP packets drain. */
    LWIP_ASSERT("runnable THREAD must see exactly four delivered packets",
                v4.received == EXPECTED_FIRST_BATCH && queued &&
                queued + v4.received == initial_packets);
    interleaved = TRUE;
}

static LONG probe_ordered_command(const LWIP_COMMAND_ARGS *args)
{
    /* Submission 1 is discarded before the worker gets the queue. */
    if (next_command == 1)
        next_command++;
    LWIP_ASSERT("command executes once in submission order", args->words[0] == next_command);
    next_command++;
    return (LONG)args->words[1];
}

static LONG probe_udp_command(const LWIP_COMMAND_ARGS *args)
{
    LWIP_ASSERT("UDP command contains the copied port", args->words[0] == UDP_PORT);
    return udp_send_probe(&v6) == ERR_OK ? E_OK : EGENRL;
}

static LONG probe_close_commands(const LWIP_COMMAND_ARGS *args)
{
    UNUSED(args);
    lwip_commands_close();
    return E_OK;
}

void lwip_probe_commands(void)
{
    LWIP_COMMAND_ID tickets[PROBE_COMMANDS] = {0};
    LWIP_COMMAND_ID replacement = 0, stale, send = 0, close = 0, abandoned = 0;
    LWIP_COMMAND_ARGS args = {{0}};
    unsigned i;
    LONG result;

    for (i = 0; i < PROBE_COMMANDS; i++) {
        args.words[0] = i;
        args.words[1] = PROBE_RESULT_BASE + i;
        LWIP_ASSERT("fill the command queue", lwip_command_submit(probe_ordered_command, &args, &tickets[i]) == E_OK);
    }
    args.words[0] = PROBE_COMMANDS;
    args.words[1] = PROBE_RESULT_BASE + PROBE_COMMANDS;
    LWIP_ASSERT("command queue rejects excess work",
                lwip_command_submit(probe_ordered_command, &args, &replacement) == EAGAIN && !replacement);
    stale = tickets[1];
    LWIP_ASSERT("discard a pending command", lwip_command_discard(&tickets[1]) == E_OK && !tickets[1]);
    LWIP_ASSERT("reuse a discarded slot", lwip_command_submit(probe_ordered_command, &args, &replacement) == E_OK);
    LWIP_ASSERT("stale ticket cannot collect reused slot", lwip_command_take(&stale, &result) == EIHNDL);

    LWIP_ASSERT("first command wakes the blocked THREAD", lwip_command_wait(&tickets[0], &result) == E_OK &&
                result == PROBE_RESULT_BASE && !tickets[0]);
    LWIP_ASSERT("the second command ran in the same batch", lwip_command_take(&tickets[2], &result) == E_OK &&
                result == PROBE_RESULT_BASE + 2 && !tickets[2]);
    LWIP_ASSERT("the third command waits for the next root pass", lwip_command_take(&tickets[3], &result) == EAGAIN);
    for (i = 3; i < PROBE_COMMANDS; i++)
        LWIP_ASSERT("collect the copied command result", lwip_command_wait(&tickets[i], &result) == E_OK &&
                    result == (LONG)(PROBE_RESULT_BASE + i) && !tickets[i]);
    LWIP_ASSERT("a replacement ticket follows earlier commands", lwip_command_wait(&replacement, &result) == E_OK &&
                result == PROBE_RESULT_BASE + PROBE_COMMANDS && !replacement);

    args.words[0] = UDP_PORT;
    LWIP_ASSERT("submit loopback UDP send", lwip_command_submit(probe_udp_command, &args, &send) == E_OK);
    LWIP_ASSERT("submit command queue close", lwip_command_submit(probe_close_commands, &args, &close) == E_OK);
    LWIP_ASSERT("queue work behind close", lwip_command_submit(probe_ordered_command, &args, &abandoned) == E_OK);
    LWIP_ASSERT("collect UDP send result", lwip_command_wait(&send, &result) == E_OK && result == E_OK);
    LWIP_ASSERT("collect close result", lwip_command_wait(&close, &result) == E_OK && result == E_OK);
    LWIP_ASSERT("close completes queued work without executing it", lwip_command_wait(&abandoned, &result) == E_OK &&
                result == EACCDN && !abandoned);
    LWIP_ASSERT("close rejects new commands", lwip_command_submit(probe_udp_command, &args, &send) == EACCDN && !send);
    commands_verified = TRUE;
    kprintf("native lwIP bounded command queue: PASS\r\n");
}

static void probe_close(LOOP_PROBE *probe)
{
    /* The FIN probe retired the servers. Abort the clients so the fixture
     * leaves no TIME_WAIT owners. The worker drains any resulting RST. */
    tcp_abort(probe->client);
    LWIP_ASSERT("close TCP test listener", tcp_close(probe->listener) == ERR_OK);
    udp_remove(probe->udp);
}

BOOL lwip_probe_step(void)
{
    if (!started_tcp && v4.received == initial_packets) {
        tcp_prepare(&v4);
        tcp_prepare(&v6);
        started_tcp = TRUE;
    }
    if (!v4.delivered || !v6.delivered || v6.received != 1 || !interleaved || !commands_verified)
        return FALSE;

    lwip_probe_tcp_retirement(v4.server, v6.server);
    probe_close(&v4);
    probe_close(&v6);
    sys_untimeout(probe_deadline, NULL);
    return TRUE;
}
