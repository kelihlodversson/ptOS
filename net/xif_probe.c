/* Exercise XIF in the isolated native network profile. GPL version 2 or later. */
#include "emutos.h"
#include "biosext.h"
#include "gemerror.h"
#include "kowner.h"
#include "ptos_xif.h"
#include "string.h"
#include "xif_dummyeth.h"
#include "xif_probe.h"

#define CHECK(expr) do { if (!(expr)) panic("XIF fixture: %s", #expr); } while (0)

static const struct netif ethernet = {
    .name = "en", .hwtype = HWTYPE_ETH, .mtu = 1500,
    .hwlocal = {.len = PTOS_XIF_ETH_ADDR_SIZE, .adr.bytes = {2, 0, 0, 0, 0, 1}}
};

static void check_invalid_devices(void)
{
    struct netif nif = ethernet;

    CHECK(if_register(NULL) == EINVAL);
    memset(nif.name, 'n', sizeof(nif.name));
    CHECK(if_register(&nif) == EINVAL);
    nif = ethernet;
    nif.unit = -1;
    CHECK(if_register(&nif) == EINVAL);
    nif = ethernet;
    nif.hwtype = 0;
    CHECK(if_register(&nif) == EAFNOSUPPORT);
    nif = ethernet;
    nif.mtu = 65536UL + 1500;
    CHECK(if_register(&nif) == EINVAL);
    nif = ethernet;
    nif.hwlocal.len = 0;
    CHECK(if_register(&nif) == EINVAL);
    CHECK(ptos_xif_id(&nif) == 0 && !if_deregister(&nif));
}

static struct netif devices[PTOS_XIF_MAX_INTERFACES];

void xif_probe_registry(void)
{
    struct netif extra = ethernet;
    struct ptos_xif_info info;
    ULONG oldest, newest, after = 0;
    uintptr_t irq;
    unsigned i;

    check_invalid_devices();
    CHECK(!ptos_xif_next(0, &info));
    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++) {
        devices[i] = ethernet;
        devices[i].unit = if_getfreeunit(devices[i].name);
        CHECK(devices[i].unit == (short)i);
        CHECK(if_register(&devices[i]) == E_OK);
    }
    oldest = ptos_xif_id(&devices[0]);
    newest = ptos_xif_id(&devices[PTOS_XIF_MAX_INTERFACES - 1]);
    CHECK(oldest && newest > oldest);
    CHECK(if_register(&devices[0]) == EEXIST && if_register(&extra) == EEXIST);
    extra.unit = if_getfreeunit(extra.name);
    CHECK(if_register(&extra) == ENOSPC && ptos_xif_id(&extra) == 0);
    CHECK(ptos_xif_get(oldest, &info) && info.unit == 0 && info.mtu == 1500);
    CHECK(!strcmp(info.name, "en") &&
          !memcmp(info.address, ethernet.hwlocal.adr.bytes, sizeof(info.address)) && !info.carrier);

    irq = kowner_irq_save();
    CHECK(ptos_xif_set_carrier(&devices[0], TRUE));
    kowner_irq_restore(irq);
    CHECK(ptos_xif_get(oldest, &info) && info.carrier);
    CHECK(if_deregister(&devices[0]) == 1 && if_deregister(&devices[0]) == 0);
    CHECK(!ptos_xif_get(oldest, &info) && !ptos_xif_set_carrier(&devices[0], FALSE));
    CHECK(if_register(&devices[0]) == E_OK);
    CHECK(ptos_xif_id(&devices[0]) > newest);
    for (i = 1; i <= PTOS_XIF_MAX_INTERFACES; i++) {
        CHECK(ptos_xif_next(after, &info) && info.id > after);
        CHECK(info.unit == (WORD)(i % PTOS_XIF_MAX_INTERFACES));
        CHECK(!info.carrier);
        after = info.id;
    }
    CHECK(!ptos_xif_next(after, &info));
    for (i = 0; i < PTOS_XIF_MAX_INTERFACES; i++)
        CHECK(if_deregister(&devices[i]) == 1);
    CHECK(!ptos_xif_next(0, &info));
    kprintf("native XIF registry and stable interface IDs: PASS\r\n");
}

ULONG xif_probe_projection_register(unsigned slot)
{
    struct netif *device = &devices[slot];

    *device = ethernet;
    device->unit = slot;
    CHECK(if_register(device) == E_OK);
    return ptos_xif_id(device);
}

void xif_probe_projection_retire(unsigned slot)
{
    CHECK(if_deregister(&devices[slot]) == 1);
}

static void check_buffer_copy(void)
{
    static const char payload[] = "IP packet";
    BUF *original, *clone, *reserved;

    CHECK(!buf_alloc(~0UL, 0, BUF_NORMAL));
    CHECK(!buf_alloc(10, 11, BUF_ATOMIC));
    original = buf_alloc(32, 3, BUF_NORMAL);
    CHECK(original && BUF_LEAD_SPACE(original) == 4 && BUF_TRAIL_SPACE(original) == 29);
    memcpy(original->dstart, payload, sizeof(payload));
    original->dend += sizeof(payload);
    original->info = 0x86dd;
    CHECK(buf_reserve(original, 4, BUF_RESERVE_START) == original);
    CHECK(!buf_reserve(original, PTOS_XIF_BUF_CAPACITY, BUF_RESERVE_END));
    clone = buf_clone(original, BUF_ATOMIC);
    CHECK(clone && clone != original && clone->links == 1 && clone->info == original->info);
    CHECK(BUF_LEAD_SPACE(clone) == BUF_LEAD_SPACE(original));
    CHECK(BUF_TRAIL_SPACE(clone) == BUF_TRAIL_SPACE(original));
    CHECK(clone->dend - clone->dstart == sizeof(payload) && !memcmp(clone->dstart, payload, sizeof(payload)));
    buf_free(clone, BUF_ATOMIC);

    buf_ref(original);
    reserved = buf_reserve(original, 15, BUF_RESERVE_START);
    CHECK(reserved && reserved != original && original->links == 1);
    CHECK(BUF_LEAD_SPACE(reserved) == 16 && BUF_TRAIL_SPACE(reserved) == BUF_TRAIL_SPACE(original));
    CHECK(reserved->info == original->info && !memcmp(reserved->dstart, payload, sizeof(payload)));
    buf_deref(original, BUF_NORMAL);
    reserved = buf_reserve(reserved, 64, BUF_RESERVE_END);
    CHECK(reserved && BUF_LEAD_SPACE(reserved) == 16 && BUF_TRAIL_SPACE(reserved) == 64);
    CHECK(!memcmp(reserved->dstart, payload, sizeof(payload)));
    buf_deref(reserved, BUF_NORMAL);
}

static void check_buffer_exhaustion(void)
{
    BUF *held[PTOS_XIF_BUF_COUNT], *reused;
    uintptr_t irq;
    unsigned i;

    irq = kowner_irq_save();
    for (i = 0; i < PTOS_XIF_BUF_COUNT; i++) {
        held[i] = buf_alloc(32, 0, BUF_ATOMIC);
        CHECK(held[i]);
    }
    CHECK(!buf_alloc(1, 0, BUF_NORMAL));
    CHECK(!buf_clone(held[0], BUF_ATOMIC));
    CHECK(!buf_reserve(held[0], 14, BUF_RESERVE_START) && held[0]->links == 1);
    CHECK(BUF_LEAD_SPACE(held[0]) == 0 && BUF_TRAIL_SPACE(held[0]) == 32);
    held[0]->info = 0x0800;
    buf_ref(held[0]);
    buf_deref(held[0], BUF_ATOMIC);
    CHECK(!buf_alloc(1, 0, BUF_ATOMIC));
    buf_deref(held[0], BUF_ATOMIC);
    reused = buf_alloc(1, 0, BUF_ATOMIC);
    CHECK(reused == held[0] && reused->links == 1 && !reused->info && !reused->queue);
    for (i = 0; i < PTOS_XIF_BUF_COUNT; i++)
        buf_deref(held[i], BUF_ATOMIC);
    kowner_irq_restore(irq);
}

static void check_device_queues(void)
{
    struct netif nif = ethernet;
    BUF *low[2], *high[3], *excess;
    unsigned i;

    nif.snd.maxqlen = 4;
    nif.rcv.maxqlen = 1;
    CHECK(if_register(&nif) == E_OK && nif.snd.maxqlen == 4 && nif.rcv.maxqlen == 1);
    low[0] = buf_alloc(1, 0, BUF_NORMAL);
    low[1] = buf_alloc(1, 0, BUF_NORMAL);
    excess = buf_alloc(1, 0, BUF_NORMAL);
    CHECK(low[0] && low[1] && excess);
    for (i = 0; i < 3; i++) {
        high[i] = buf_alloc(1, 0, BUF_NORMAL);
        CHECK(high[i]);
    }
    CHECK(if_enqueue(&nif.snd, low[0], 0) == E_OK);
    CHECK(if_enqueue(&nif.snd, low[1], 0) == E_OK);
    CHECK(if_enqueue(&nif.snd, high[0], 1) == E_OK);
    CHECK(if_enqueue(&nif.snd, high[1], -1) == E_OK);
    CHECK(if_enqueue(&nif.snd, excess, 1) == ENSMEM);
    CHECK(if_dequeue(&nif.snd) == low[0] && if_enqueue(&nif.snd, high[2], 1) == E_OK);
    CHECK(if_enqueue(&nif.snd, low[0], 0) == ENSMEM);
    CHECK(if_dequeue(&nif.snd) == high[0]);
    CHECK(if_dequeue(&nif.snd) == high[1]);
    CHECK(if_dequeue(&nif.snd) == low[1]);
    CHECK(if_dequeue(&nif.snd) == high[2]);
    CHECK(if_dequeue(&nif.snd) == NULL);
    buf_deref(low[1], BUF_NORMAL);
    for (i = 0; i < 3; i++)
        buf_deref(high[i], BUF_NORMAL);

    low[0] = buf_alloc(1, 0, BUF_NORMAL);
    high[0] = buf_alloc(1, 0, BUF_NORMAL);
    CHECK(low[0] && high[0]);
    CHECK(if_enqueue(&nif.snd, low[0], 0) == E_OK);
    buf_ref(low[0]);
    CHECK(if_enqueue(&nif.rcv, low[0], 1) == EALREADY && low[0]->links == 1 && !nif.rcv.qlen);
    buf_ref(high[0]);
    CHECK(if_enqueue(&nif.rcv, high[0], 1) == E_OK);
    CHECK(if_deregister(&nif) == 1 && !if_dequeue(&nif.snd) && !if_dequeue(&nif.rcv));
    CHECK(high[0]->links == 1 && !high[0]->queue);
    buf_deref(high[0], BUF_NORMAL);
}

void xif_probe_buffers(void)
{
    check_buffer_copy();
    check_device_queues();
    check_buffer_exhaustion();
    kprintf("native XIF packet buffers and queue ownership: PASS\r\n");
}

/* IPv6 multicast Ethernet header, IPv6 header and Ethernet padding. */
static const UBYTE incoming[60] = {
    0x33, 0x33, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 0x86, 0xdd,
    0x60, 0, 0, 0, 0, 0, 59, 64, 0xfe, 0x80,
    [37] = 2, [38] = 0xff, [39] = 2, [53] = 1,
};

static BUF *make_frame(void)
{
    BUF *buf = buf_alloc(sizeof(incoming) + 1, 0, BUF_ATOMIC);

    CHECK(buf);
    /* A native driver can supply an unaligned wire header. */
    buf->dstart++;
    memcpy(buf->dstart, incoming, sizeof(incoming));
    buf->dend = buf->dstart + sizeof(incoming);
    return buf;
}

static void check_received_frame(BUF *buf)
{
    CHECK(buf && !buf->ethernet_stripped);
    CHECK(buf->dend - buf->dstart == sizeof(incoming));
    CHECK(!memcmp(buf->dstart, incoming, sizeof(incoming)));
    buf_deref(buf, BUF_NORMAL);
}

static void check_header_build(struct netif *nif)
{
    BUF *buf = buf_alloc(1, 0, BUF_NORMAL);

    CHECK(buf);
    *buf->dend++ = 'A';
    buf = eth_build_hdr(buf, nif, (const char *)incoming, (short)PKTYPE_IPV6);
    CHECK(buf && buf->dend - buf->dstart == PTOS_XIF_ETH_HEADER_SIZE + 1);
    CHECK(!memcmp(buf->dstart, incoming, PTOS_XIF_ETH_ADDR_SIZE));
    CHECK(!memcmp(buf->dstart + PTOS_XIF_ETH_ADDR_SIZE, nif->hwlocal.adr.bytes, PTOS_XIF_ETH_ADDR_SIZE));
    CHECK((UBYTE)buf->dstart[12] == 0x86 && (UBYTE)buf->dstart[13] == 0xdd && buf->dstart[14] == 'A');
    CHECK((UWORD)eth_remove_hdr(buf) == PKTYPE_IPV6 && *buf->dstart == 'A');
    buf_ref(buf);
    CHECK(!eth_build_hdr(buf, nif, (const char *)incoming, 1500) && buf->links == 1);
    buf_deref(buf, BUF_NORMAL);
}

static void check_frame_drop(struct netif *nif, LONG error, BUF *buf)
{
    buf_ref(buf);
    CHECK(ptos_xif_input_frame(nif, buf) == error && buf->links == 1);
    buf_deref(buf, BUF_NORMAL);
}

void xif_probe_ethernet(void)
{
    struct netif nif = ethernet;
    struct ptos_xif_info info;
    BUF *buf, *clone;
    ULONG id;
    short type;
    uintptr_t irq;

    nif.mtu = 1280;
    nif.rcv.maxqlen = 1;
    CHECK(if_register(&nif) == E_OK && (id = ptos_xif_id(&nif)) != 0);
    check_header_build(&nif);
    CHECK(!ptos_xif_recv(id));

    buf = make_frame();
    irq = kowner_irq_save();
    CHECK(ptos_xif_input_frame(&nif, buf) == E_OK);
    kowner_irq_restore(irq);
    check_frame_drop(&nif, ENSMEM, make_frame());
    check_received_frame(ptos_xif_recv(id));

    buf = make_frame();
    type = eth_remove_hdr(buf);
    CHECK((UWORD)type == PKTYPE_IPV6 && buf->dend - buf->dstart == sizeof(incoming) - PTOS_XIF_ETH_HEADER_SIZE);
    clone = buf_clone(buf, BUF_ATOMIC);
    CHECK(clone);
    buf_deref(buf, BUF_ATOMIC);
    clone = buf_reserve(clone, 24, BUF_RESERVE_START);
    CHECK(clone && BUF_LEAD_SPACE(clone) >= 24);
    irq = kowner_irq_save();
    CHECK(if_input(&nif, clone, 0, type) == E_OK);
    kowner_irq_restore(irq);
    check_received_frame(ptos_xif_recv(id));

    buf = make_frame();
    CHECK((UWORD)eth_remove_hdr(buf) == PKTYPE_IPV6);
    buf_ref(buf);
    CHECK(if_input(&nif, buf, 0, PKTYPE_IP) == EINVAL && buf->links == 1);
    check_frame_drop(&nif, EINVAL, buf);
    buf = make_frame();
    buf->dend = buf->dstart + PTOS_XIF_ETH_HEADER_SIZE - 1;
    CHECK(eth_remove_hdr(buf) == 0 && !buf->ethernet_stripped);
    check_frame_drop(&nif, EINVAL, buf);
    buf = make_frame();
    buf->dstart[12] = 0;
    check_frame_drop(&nif, EOPNOTSUPP, buf);
    buf = buf_alloc(nif.mtu + PTOS_XIF_ETH_HEADER_SIZE + 1, 0, BUF_ATOMIC);
    CHECK(buf);
    memcpy(buf->dstart, incoming, PTOS_XIF_ETH_HEADER_SIZE);
    buf->dend = buf->dstart + nif.mtu + PTOS_XIF_ETH_HEADER_SIZE + 1;
    check_frame_drop(&nif, EMSGSIZE, buf);

    CHECK(!ptos_xif_recv(id));
    CHECK(ptos_xif_input_frame(&nif, make_frame()) == E_OK);
    CHECK(ptos_xif_set_receive_enabled(id, FALSE));
    CHECK(!ptos_xif_recv(id));
    check_frame_drop(&nif, EACCDN, make_frame());
    buf = make_frame();
    type = eth_remove_hdr(buf);
    CHECK(type && if_input(&nif, buf, 0, type) == EACCDN);
    check_buffer_exhaustion();
    CHECK(ptos_xif_set_receive_enabled(id, TRUE));
    CHECK(ptos_xif_input_frame(&nif, make_frame()) == E_OK);
    CHECK(ptos_xif_get(id, &info) && info.in_packets == 4 && info.in_errors == 8);
    CHECK(if_deregister(&nif) == 1 && !ptos_xif_recv(id));
    check_frame_drop(&nif, EUNDEV, make_frame());
    check_buffer_exhaustion();
    kprintf("native XIF Ethernet II framing and admission: PASS\r\n");
}

static BUF *dummyeth_frame(const UBYTE *destination, const UBYTE *source, UBYTE marker)
{
    BUF *buf = make_frame();

    memcpy(buf->dstart, destination, PTOS_XIF_ETH_ADDR_SIZE);
    memcpy(buf->dstart + PTOS_XIF_ETH_ADDR_SIZE, source, PTOS_XIF_ETH_ADDR_SIZE);
    buf->dend[-1] = marker;
    return buf;
}

static void check_dummyeth_frame(ULONG id, const UBYTE *destination, const UBYTE *source, UBYTE marker)
{
    BUF *buf = ptos_xif_recv(id);
    unsigned offset = 2 * PTOS_XIF_ETH_ADDR_SIZE;

    CHECK(buf && buf->links == 1 && !buf->ethernet_stripped);
    CHECK(buf->dend - buf->dstart == sizeof(incoming));
    CHECK(!memcmp(buf->dstart, destination, PTOS_XIF_ETH_ADDR_SIZE));
    CHECK(!memcmp(buf->dstart + PTOS_XIF_ETH_ADDR_SIZE, source, PTOS_XIF_ETH_ADDR_SIZE));
    CHECK(!memcmp(buf->dstart + offset, incoming + offset, sizeof(incoming) - offset - 1));
    CHECK((UBYTE)buf->dend[-1] == marker);
    buf_deref(buf, BUF_NORMAL);
}

void xif_probe_dummyeth(void)
{
    static const UBYTE broadcast[] = {255, 255, 255, 255, 255, 255};
    static const UBYTE other[] = {2, 0, 0, 0, 0, 2};
    struct ptos_xif_info info;
    ULONG id = xif_dummyeth_start(), replacement;
    unsigned i;

    CHECK(id && xif_dummyeth_start() == id);
    CHECK(ptos_xif_get(id, &info) && !strcmp(info.name, "en") && info.carrier);
    CHECK(ptos_xif_send_frame(id, dummyeth_frame(info.address, info.address, 0x81)) == E_OK);
    check_dummyeth_frame(id, info.address, info.address, 0x81);
    CHECK(ptos_xif_send_frame(id, dummyeth_frame(other, info.address, 0x82)) == E_OK);
    CHECK(!ptos_xif_recv(id));

    for (i = 0; i < XIF_DUMMYETH_QUEUE_LIMIT; i++)
        CHECK(ptos_xif_send_frame(id, dummyeth_frame(broadcast, info.address, i)) == E_OK);
    CHECK(ptos_xif_send_frame(id, dummyeth_frame(broadcast, info.address, i)) == ENSMEM);
    for (i = 0; i < XIF_DUMMYETH_QUEUE_LIMIT; i++)
        check_dummyeth_frame(id, broadcast, info.address, i);
    CHECK(!ptos_xif_recv(id));

    CHECK(ptos_xif_send_frame(id, dummyeth_frame(broadcast, info.address, 0x83)) == E_OK);
    CHECK(ptos_xif_get(id, &info) && info.in_packets == XIF_DUMMYETH_QUEUE_LIMIT + 2 && info.in_errors == 1);
    CHECK(info.out_packets == XIF_DUMMYETH_QUEUE_LIMIT + 3 && info.out_errors == 1);
    CHECK(xif_dummyeth_stop() && !ptos_xif_get(id, &info) && !ptos_xif_recv(id));
    replacement = xif_dummyeth_start();
    CHECK(replacement > id && ptos_xif_get(replacement, &info) && info.carrier);
    CHECK(!info.in_packets && !info.in_errors && !info.out_packets && !info.out_errors);
    CHECK(ptos_xif_send_frame(id, dummyeth_frame(broadcast, info.address, 0x84)) == EUNDEV);
    CHECK(!ptos_xif_recv(replacement) && xif_dummyeth_stop());
    check_buffer_exhaustion();
    kprintf("native XIF FreeMiNT dummyeth loopback: PASS\r\n");
}

static struct netif adapter_device;
static unsigned arp_replies, dad_solicitations;
static const UBYTE arp_peer[] = {2, 0, 0, 0, 0, 2};

static void check_adapter_output(struct netif *nif, const BUF *buf, const void *destination, UWORD type)
{
    static const UBYTE dad_target[16] = {0x20, 1, 0x0d, 0xb8, [15] = 1};
    static const UBYTE unspecified[16] = {0};
    const UBYTE *arp = (const UBYTE *)buf->dstart;

    /* The expected DAD solicitation has an unspecified IPv6 source. */
    if (type == PKTYPE_IPV6 && buf->dend - buf->dstart >= 64 &&
        arp[6] == 58 && arp[7] == 255 && arp[40] == 135 &&
        !memcmp(arp + 8, unspecified, sizeof(unspecified)) &&
        !memcmp(arp + 48, dad_target, sizeof(dad_target)))
        dad_solicitations++;

    if (type != PKTYPE_ARP || buf->dend - buf->dstart < 28 || arp[6] != 0 || arp[7] != 2)
        return;
    CHECK(!memcmp(destination, arp_peer, sizeof(arp_peer)));
    CHECK(!memcmp(arp + 8, nif->hwlocal.adr.bytes, PTOS_XIF_ETH_ADDR_SIZE));
    CHECK(!memcmp(arp + 18, arp_peer, sizeof(arp_peer)) && arp[17] == 1 && arp[27] == 2);
    CHECK(if_deregister(nif) == 0 && ptos_xif_id(nif));
    arp_replies++;
}

static long _cdecl adapter_raw_output(struct netif *nif, BUF *buf)
{
    UWORD type;

    CHECK(buf->dend - buf->dstart >= PTOS_XIF_ETH_HEADER_SIZE);
    CHECK(!memcmp(buf->dstart + PTOS_XIF_ETH_ADDR_SIZE, nif->hwlocal.adr.bytes, PTOS_XIF_ETH_ADDR_SIZE));
    type = (UWORD)eth_remove_hdr(buf);
    CHECK(type);
    check_adapter_output(nif, buf, buf->ethernet_header, type);
    buf_deref(buf, BUF_NORMAL);
    return E_OK;
}

static long _cdecl adapter_legacy_output(struct netif *nif, BUF *buf, const char *destination,
                                         short length, short type)
{
    CHECK(length == PTOS_XIF_ETH_ADDR_SIZE && buf->ethernet_stripped);
    check_adapter_output(nif, buf, destination, (UWORD)type);
    buf_deref(buf, BUF_NORMAL);
    return E_OK;
}

ULONG xif_probe_adapter_register(BOOL native_output)
{
    struct ptos_xif_extensions extensions = {
        .version = PTOS_XIF_EXT_VERSION,
        .size = sizeof(extensions),
        .capabilities = PTOS_XIF_EXT_TX_FRAME,
        .output_frame = adapter_raw_output,
    };

    adapter_device = ethernet;
    adapter_device.rcv.maxqlen = 8;
    arp_replies = dad_solicitations = 0;
    if (native_output) {
        extensions.version++;
        CHECK(ptos_xif_register(&adapter_device, &extensions) == EINVAL);
        extensions.version--;
        CHECK(ptos_xif_register(&adapter_device, &extensions) == E_OK);
    } else {
        adapter_device.output = adapter_legacy_output;
        CHECK(if_register(&adapter_device) == E_OK);
    }
    CHECK(ptos_xif_set_carrier(&adapter_device, TRUE));
    return ptos_xif_id(&adapter_device);
}

void xif_probe_adapter_set_carrier(BOOL carrier)
{
    CHECK(ptos_xif_set_carrier(&adapter_device, carrier));
}

void xif_probe_adapter_input(const void *frame, unsigned length, BOOL legacy)
{
    BUF *buf = buf_alloc(length, 0, BUF_ATOMIC);

    CHECK(buf);
    memcpy(buf->dstart, frame, length);
    buf->dend += length;
    if (legacy) {
        short type = eth_remove_hdr(buf);

        CHECK(type && if_input(&adapter_device, buf, 0, type) == E_OK);
    } else {
        CHECK(ptos_xif_input_frame(&adapter_device, buf) == E_OK);
    }
}

unsigned xif_probe_adapter_solicitations(void)
{
    return dad_solicitations;
}

unsigned xif_probe_adapter_replies(void)
{
    return arp_replies;
}

void xif_probe_adapter_retire(void)
{
    CHECK(if_deregister(&adapter_device) == 1);
    check_buffer_exhaustion();
}

void xif_probe_config_device(void)
{
    static struct netif device;

    /* An addressable interface with no carrier or wire callbacks lets the
     * userspace suite exercise checked copies and PROCESS authorization. */
    device = ethernet;
    strcpy(device.name, "cfg");
    CHECK(if_register(&device) == E_OK);
}
