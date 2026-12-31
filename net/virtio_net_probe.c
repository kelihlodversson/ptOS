/* QEMU Ethernet exchange through the native XIF driver. GPL version 2 or later. */
#include "emutos.h"
#include "biosext.h"
#include "gemerror.h"
#include "kprint.h"
#include "ptos_xif_core.h"
#include "string.h"
#include "virtio_net.h"
#include "../util/virtio.h"

#define CHECK(expr) do { if (!(expr)) panic("virtio-net fixture: %s", #expr); } while (0)
#define FRAME_SIZE 60U
#define TEST_POLLS 100000U

static void ethernet_header(UBYTE *frame, const UBYTE *dst, const UBYTE *src, UWORD type)
{
    memset(frame, 0, FRAME_SIZE);
    memcpy(frame, dst, PTOS_XIF_ETH_ADDR_SIZE);
    memcpy(frame + PTOS_XIF_ETH_ADDR_SIZE, src, PTOS_XIF_ETH_ADDR_SIZE);
    frame[12] = (UBYTE)(type >> 8);
    frame[13] = (UBYTE)type;
}

static void arp_request(UBYTE *frame, const UBYTE *dst, const UBYTE *src)
{
    static const UBYTE header[] = {0, 1, 8, 0, 6, 4, 0, 1};
    static const UBYTE sender[] = {192, 0, 2, 1};
    static const UBYTE target[] = {192, 0, 2, 2};
    UBYTE *arp = frame + PTOS_XIF_ETH_HEADER_SIZE;

    ethernet_header(frame, dst, src, PKTYPE_ARP);
    memcpy(arp, header, sizeof(header));
    memcpy(arp + 8, src, PTOS_XIF_ETH_ADDR_SIZE);
    memcpy(arp + 14, sender, sizeof(sender));
    memcpy(arp + 24, target, sizeof(target));
}

static void ipv6_multicast(UBYTE *frame, const UBYTE *src)
{
    static const UBYTE dst[] = {0x33, 0x33, 0, 0, 0, 1};
    static const UBYTE ip[40] = {
        [0] = 0x60,
        [6] = 59,                   /* No next header. */
        [7] = 1,
        [8] = 0xfe, [9] = 0x80, [23] = 2,
        [24] = 0xff, [25] = 0x02, [39] = 1,
    };

    ethernet_header(frame, dst, src, PKTYPE_IPV6);
    memcpy(frame + PTOS_XIF_ETH_HEADER_SIZE, ip, sizeof(ip));
}

static LONG send(ULONG id, const UBYTE *frame)
{
    BUF *buf = buf_alloc(FRAME_SIZE, 0, BUF_NORMAL);

    CHECK(buf);
    memcpy(buf->dstart, frame, FRAME_SIZE);
    buf->dend += FRAME_SIZE;
    return ptos_xif_send_frame(id, buf);
}

static void send_when_writable(ULONG id, const UBYTE *frame)
{
    ULONG polls;
    LONG result = EAGAIN;

    for (polls = 0; polls < TEST_POLLS && result == EAGAIN; polls++) {
        virtio_net_poll();
        result = send(id, frame);
    }
    CHECK(result == E_OK);
}

static void receive(ULONG id, const UBYTE *frame, unsigned expected)
{
    ULONG polls;
    unsigned seen = 0;

    for (polls = 0; polls < TEST_POLLS && seen < expected; polls++) {
        BUF *buf;

        virtio_net_poll();
        while ((buf = ptos_xif_recv(id)) != NULL) {
            CHECK(buf->dend - buf->dstart == FRAME_SIZE);
            CHECK(!memcmp(buf->dstart, frame, FRAME_SIZE));
            buf_deref(buf, BUF_NORMAL);
            seen++;
        }
    }
    CHECK(seen == expected);
}

static void check_identity(const struct ptos_xif_info *info, UWORD unit)
{
    CHECK(info->carrier && info->unit == unit);
    CHECK((info->address[5] == 1 && info->mtu == 1400) ||
          (info->address[5] == 2 && info->mtu == 1500));
}

void virtio_net_probe(void)
{
    struct ptos_xif_info first, second;
    UBYTE frame[FRAME_SIZE];
    ULONG a, b, reopened_a, reopened_b;
    unsigned i;

    a = virtio_net_start(0);
    if (!a)
        return;                      /* The main suite requires the wire-test receipt. */
    b = virtio_net_start(1);
    CHECK(b && a != b);
    CHECK(ptos_xif_get(a, &first) && ptos_xif_get(b, &second));
    check_identity(&first, 0);
    check_identity(&second, 1);
    CHECK(first.address[5] != second.address[5]);

    arp_request(frame, second.address, first.address);
    for (i = 0; i < VIRTIO_QUEUE_SIZE; i++)
        CHECK(send(a, frame) == E_OK);
    CHECK(send(a, frame) == EAGAIN);
    receive(b, frame, VIRTIO_QUEUE_SIZE);
    frame[FRAME_SIZE - 1] = 0x5a;
    send_when_writable(a, frame);
    receive(b, frame, 1);

    ipv6_multicast(frame, second.address);
    CHECK(send(b, frame) == E_OK);
    receive(a, frame, 1);
    CHECK(virtio_net_stop(0) && virtio_net_stop(1));
    CHECK(!ptos_xif_get(a, &first) && !ptos_xif_get(b, &second));

    reopened_a = virtio_net_start(0);
    reopened_b = virtio_net_start(1);
    CHECK(reopened_a && reopened_b && reopened_a != a && reopened_b != b);
    send_when_writable(reopened_b, frame);
    receive(reopened_a, frame, 1);
    CHECK(virtio_net_stop(0) && virtio_net_stop(1));
    CHECK(!ptos_xif_get(reopened_a, &first) && !ptos_xif_get(reopened_b, &second));
    kprintf("native virtio-net XIF Ethernet on two queues: PASS\r\n");
}
