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
