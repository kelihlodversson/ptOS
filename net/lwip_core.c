/* Raw lwIP on the native scheduler root. GPL version 2 or later. */
#include "emutos.h"
#include "biosdefs.h"
#include "fpoll_kernel.h"
#include "gemerror.h"
#include "krandom.h"
#include "ksched.h"
#include "lwip_core.h"
#include "lwip_stream.h"
#include "lwip_udp.h"
#include "lwip/init.h"
#include "lwip/ip.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/ip6.h"
#include "lwip/memp.h"
#include "lwip/netif.h"
#include "lwip/stats.h"
#include "lwip/sys.h"
#include "lwip/timeouts.h"
#include "lwip_commands.h"
#include "lwip_random.h"
#include "lwip_local.h"
#include "lwip_xif.h"
#if CONF_WITH_VIRTIO || CONF_WITH_PCI_PC
#include "virtio_net.h"
#endif
#if CONF_WITH_LWIP_LOOPBACK_TEST
#include "lwip_probe.h"
#include "xif_probe.h"
#include "virtio_probe.h"
#if CONF_WITH_PCI_PC
#include "xif_rtl8139.h"
#endif
#endif

#define LOOP_QUEUE_LIMIT 8
#define LOOP_BATCH_LIMIT 4
#define LOOP_MTU 1500
static struct netif loopback;
static struct local_packet {
    struct pbuf *payload;
    ULONG interface_id;
} packets[LOOP_QUEUE_LIMIT];
static unsigned head, queued;
static BOOL in_worker;

#if CONF_WITH_LWIP_LOOPBACK_TEST
#define LOOP_TEST_SEED 0x1218cafeU
static u32_t clock_offset, random_state = LOOP_TEST_SEED;
static enum {
    CORE_UNARMED, CORE_ARMED, CORE_STARTING, CORE_TEST_TIMER, CORE_TEST_PACKETS,
    CORE_DRAINING, CORE_SOCKET_ONLINE
} core_state;
static BOOL first_batch_done;

void lwip_core_arm(void)
{
    if (core_state != CORE_UNARMED || ksched_active() || ksched_dispatching())
        panic("lwIP: qualification requires a fresh synchronous launch");
    core_state = CORE_ARMED;
}

BOOL lwip_core_armed(void)
{
    return core_state == CORE_ARMED;
}

#else
static enum {
    CORE_STARTING, CORE_SOCKET_ONLINE, CORE_OFFLINE
} core_state = CORE_STARTING;
static ULONG online_epoch;
#endif

LONG lwip_core_status(void)
{
#if CONF_WITH_NATIVE_IP
    if (core_state == CORE_STARTING)
        return EAGAIN;
    if (core_state == CORE_SOCKET_ONLINE && krandom_epoch() != online_epoch)
        return EACCDN;
#endif
    return core_state == CORE_SOCKET_ONLINE ? E_OK : EACCDN;
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
BOOL lwip_core_qualified(void)
{
    return lwip_core_status() == E_OK;
}
#else
BOOL lwip_core_shutdown(void)
{
    core_state = CORE_OFFLINE;
    lwip_random_forget_isn();
#if CONF_WITH_VIRTIO || CONF_WITH_PCI_PC
    return virtio_net_stop_all();
#else
    return TRUE;
#endif
}
#endif

void ptos_lwip_assert_core(void)
{
    if (!in_worker)
        panic("lwIP called outside scheduler root service");
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
struct netif *lwip_test_loopback(void)
{
    ptos_lwip_assert_core();
    return &loopback;
}
#endif

uint32_t ptos_lwip_rand(void)
{
#if CONF_WITH_NATIVE_IP
    uint32_t sample;
#endif

    ptos_lwip_assert_core();
#if CONF_WITH_LWIP_LOOPBACK_TEST
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
#else
    if (krandom_read(&sample, sizeof(sample)) != E_OK)
        panic("lwIP: random request before trusted entropy");
    return sample;
#endif
}

int ptos_lwip_netif_number(const char *text)
{
    unsigned number = 0;

    while (*text >= '0' && *text <= '9') {
        number = number * 10 + (*text++ - '0');
        if (number > UINT8_MAX)
            return 0;
    }
    return number;
}

static u32_t monotonic_ms(void)
{
    return (u32_t)fpoll_now() * (1000U / CLOCKS_PER_SEC);
}

u32_t sys_now(void)
{
    ptos_lwip_assert_core();
#if CONF_WITH_LWIP_LOOPBACK_TEST
    return monotonic_ms() + clock_offset;
#else
    return monotonic_ms();
#endif
}

/* The transmitter still owns its pbuf. Retain a pool copy with no alias
 * to a PCB's reused send buffer. Pool allocation and queue use are bounded. */
err_t lwip_local_enqueue(struct pbuf *packet, ULONG interface_id)
{
    struct pbuf *copy;

    ptos_lwip_assert_core();
    if (packet->tot_len > LOOP_MTU)
        return ERR_BUF;
    if (queued == LOOP_QUEUE_LIMIT)
        return ERR_MEM;
    copy = pbuf_clone(PBUF_RAW, PBUF_POOL, packet);
    if (!copy)
        return ERR_MEM;
    packets[(head + queued) % LOOP_QUEUE_LIMIT] = (struct local_packet){copy, interface_id};
    queued++;
    return ERR_OK;
}

static err_t loop_output4(struct netif *dev, struct pbuf *packet, const ip4_addr_t *dest)
{
    LWIP_UNUSED_ARG(dev);
    return ip4_addr_isloopback(dest) ? lwip_local_enqueue(packet, 0) : ERR_RTE;
}

static err_t loop_output6(struct netif *dev, struct pbuf *packet, const ip6_addr_t *dest)
{
    LWIP_UNUSED_ARG(dev);
    return ip6_addr_isloopback(dest) ? lwip_local_enqueue(packet, 0) : ERR_RTE;
}

int ptos_lwip_ip6_input(struct pbuf *packet, struct netif *input)
{
    const struct ip6_hdr *header = packet->payload;

    /* lwIP has checked that the fixed header fits the first pbuf. */
    if (input == &loopback ||
        (!ip6_addr_isloopback(&header->src) && !ip6_addr_isloopback(&header->dest)))
        return 0;
    pbuf_free(packet);
    return 1;
}

#if CONF_WITH_NATIVE_IP
int ptos_lwip_ip4_input(struct pbuf *packet, struct netif *input)
{
    const struct ip_hdr *header = packet->payload;

    /* lwIP calls this after validating that the fixed header fits. */
    if (input == &loopback ||
        (!ip4_addr_isloopback(&header->src) && !ip4_addr_isloopback(&header->dest)))
        return 0;
    pbuf_free(packet);
    return 1;
}

struct netif *ptos_lwip_ip4_route(const ip4_addr_t *source, const ip4_addr_t *destination)
{
    if (ip4_addr_isloopback(destination))
        return &loopback;
    return lwip_xif_local_route4(source, destination);
}

struct netif *ptos_lwip_ip6_route(const ip6_addr_t *source, const ip6_addr_t *destination)
{
    if (ip6_addr_isloopback(destination))
        return &loopback;
    return lwip_xif_local_route6(source, destination);
}
#endif

static err_t loop_init(struct netif *dev)
{
    dev->name[0] = 'l';
    dev->name[1] = 'o';
    dev->mtu = LOOP_MTU;
    dev->output = loop_output4;
    dev->output_ip6 = loop_output6;
    dev->flags = NETIF_FLAG_LINK_UP;
    return ERR_OK;
}

static void core_start(void)
{
    ip4_addr_t address, mask;
    ip6_addr_t address6;
#if CONF_WITH_LWIP_LOOPBACK_TEST
    uint8_t sample = 0xa5;

    LWIP_ASSERT("kernel randomness known answers", krandom_known_answers());
    if (!krandom_ready())
        LWIP_ASSERT("unseeded kernel randomness leaves output untouched",
                    krandom_read(&sample, sizeof(sample)) == EAGAIN && sample == 0xa5);
    kprintf("native kernel randomness primitives: PASS\r\n");

    xif_probe_registry();
    xif_probe_buffers();
    xif_probe_ethernet();
    xif_probe_dummyeth();
#if CONF_WITH_VIRTIO
    virtio_probe_queues();
#endif
#if CONF_WITH_PCI_PC
    virtio_probe_pci();
#endif
    /* Exercise the 32-bit modular millisecond clock on every test boot. */
    clock_offset = UINT32_MAX - 100U - monotonic_ms();
#endif
    lwip_init();
    IP4_ADDR(&address, 127, 0, 0, 1);
    IP4_ADDR(&mask, 255, 0, 0, 0);
    ip6_addr_set_loopback(&address6);
    LWIP_ASSERT("add loopback", netif_add(&loopback, &address, &mask, NULL,
                                          NULL, loop_init, ip_input) == &loopback);
    netif_ip6_addr_set(&loopback, 0, &address6);
    netif_ip6_addr_set_state(&loopback, 0, IP6_ADDR_PREFERRED);
    netif_set_up(&loopback);
    lwip_commands_open();
#if CONF_WITH_LWIP_LOOPBACK_TEST
    core_state = CORE_TEST_TIMER;
    lwip_probe_arm_timers();
#else
    core_state = CORE_SOCKET_ONLINE;
#if CONF_WITH_VIRTIO || CONF_WITH_PCI_PC
    kprintf("native IP core: online with %u virtio Ethernet interfaces\r\n",
            virtio_net_start_all());
#else
    kprintf("native IP core: online\r\n");
#endif
#endif
}

BOOL lwip_core_active(void)
{
#if CONF_WITH_LWIP_LOOPBACK_TEST
    return core_state >= CORE_STARTING;
#else
    return core_state == CORE_SOCKET_ONLINE ||
           (core_state == CORE_STARTING && krandom_ready());
#endif
}

BOOL lwip_core_run(BOOL after_idle)
{
    BOOL commands_pending, xif_pending;
    unsigned work;
#if CONF_WITH_LWIP_LOOPBACK_TEST
    BOOL timer_passed;
#else
    BOOL driver_pending = FALSE;

    UNUSED(after_idle);
#endif

    LWIP_ASSERT("single active root executor", lwip_core_active() && !in_worker);
    in_worker = TRUE;
#if CONF_WITH_NATIVE_IP
    if (core_state == CORE_STARTING) {
        online_epoch = krandom_epoch();
        core_start();
    } else if (core_state == CORE_SOCKET_ONLINE && krandom_epoch() != online_epoch) {
        lwip_commands_close();
        if (!lwip_core_shutdown())
            kprintf("native IP core: Ethernet reset incomplete, DMA storage retained\r\n");
        while (queued) {
            pbuf_free(packets[head].payload);
            head = (head + 1) % LOOP_QUEUE_LIMIT;
            queued--;
        }
        fpoll_notify();
        in_worker = FALSE;
        return FALSE;
    }
#if CONF_WITH_VIRTIO || CONF_WITH_PCI_PC
    driver_pending = virtio_net_poll();
#endif
    sys_check_timeouts();
#else
    if (core_state == CORE_STARTING)
        core_start();
    timer_passed = lwip_probe_check_timeouts(after_idle);
    if (core_state == CORE_TEST_TIMER && timer_passed) {
        lwip_probe_start(&loopback, LOOP_QUEUE_LIMIT);
        core_state = CORE_TEST_PACKETS;
    }
#endif
#if CONF_WITH_LWIP_LOOPBACK_TEST
    if (core_state == CORE_SOCKET_ONLINE)
#endif
    {
        lwip_udp_retire();
        lwip_stream_service();
    }
    commands_pending = lwip_commands_run();
    /* Work generated by input callbacks is eligible in a later batch. */
    work = LWIP_MIN(queued, LOOP_BATCH_LIMIT);
    while (work--) {
        struct local_packet packet = packets[head];

        head = (head + 1) % LOOP_QUEUE_LIMIT;
        queued--;
#if CONF_WITH_NATIVE_IP
        if (packet.interface_id) {
            lwip_xif_local_input(packet.interface_id, packet.payload);
            continue;
        }
#endif
        if (loopback.input(packet.payload, &loopback) != ERR_OK)
            pbuf_free(packet.payload);
    }
#if CONF_WITH_LWIP_LOOPBACK_TEST
    if (core_state == CORE_TEST_PACKETS) {
        first_batch_done = TRUE;
        if (lwip_probe_step()) {
            lwip_commands_close();
            core_state = CORE_DRAINING;
        }
    }
    if (core_state == CORE_DRAINING && !queued) {
        lwip_probe_tcp_bind_rollback();
        lwip_random_probe();
        lwip_xif_probe();
#if CONF_WITH_VIRTIO || CONF_WITH_PCI_PC
        virtio_net_probe();
#endif
#if CONF_WITH_PCI_PC
        xif_rtl8139_probe();
#endif
        LWIP_ASSERT("loopback released packet storage", !lwip_stats.mem.used &&
                    !MEMP_STATS_GET(used, MEMP_PBUF_POOL));
        LWIP_ASSERT("loopback released transport PCBs", !MEMP_STATS_GET(used, MEMP_UDP_PCB) &&
                    !MEMP_STATS_GET(used, MEMP_TCP_PCB) && !MEMP_STATS_GET(used, MEMP_TCP_PCB_LISTEN));
        LWIP_ASSERT("loopback collected every command", lwip_commands_empty());
        lwip_commands_open();
        core_state = CORE_SOCKET_ONLINE;
        kprintf("native lwIP dual-stack loopback, bounded queues and idle timers: PASS\r\n");
    }
#endif
    xif_pending = lwip_xif_run();
    in_worker = FALSE;
#if CONF_WITH_NATIVE_IP
    xif_pending |= driver_pending;
#endif
    return queued != 0 || commands_pending || xif_pending;
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
static BOOL probe_batch_ready(void *unused)
{
    UNUSED(unused);
    return first_batch_done;
}

static BOOL probe_finished(void *unused)
{
    UNUSED(unused);
    return lwip_core_qualified();
}

void lwip_core_qualify(void)
{
    if (!lwip_core_armed())
        panic("lwIP: qualification launch was not armed");

    /* Block a real native THREAD across the deadline. The timer's worker
     * pass fills the queue and processes one batch before waking it. */
    core_state = CORE_STARTING;
    if (!ksched_block(probe_batch_ready, NULL) || !probe_batch_ready(NULL))
        panic("lwIP: qualification THREAD missed the first packet batch");
    lwip_probe_observe_thread(queued);
    lwip_probe_commands();
    if (!ksched_block(probe_finished, NULL) || !probe_finished(NULL))
        panic("lwIP: qualification THREAD resumed before cleanup");
}
#endif
