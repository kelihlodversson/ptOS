/* Exercise XIF in the isolated native network profile. GPL version 2 or later. */
#include "emutos.h"
#include "biosext.h"
#include "gemerror.h"
#include "kowner.h"
#include "ptos_xif.h"
#include "string.h"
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

void xif_probe_registry(void)
{
    struct netif devices[PTOS_XIF_MAX_INTERFACES], extra = ethernet;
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
