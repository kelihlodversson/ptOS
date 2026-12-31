/* Adapted from FreeMiNT dummyeth.c by Kay Roemer (1994).
 * Upstream: freemint/freemint, 7bc14ebbb4cf8723bbb5402984aa97a6983471fa.
 * Distributed under the GNU General Public License, version 2. */
#include "emutos.h"
#include "gemerror.h"
#include "ptos_xif.h"
#include "string.h"
#include "xif_dummyeth.h"

static long _cdecl dummy_output(struct netif *nif, BUF *buf, const char *destination, short length, short type)
{
    static const UBYTE broadcast[PTOS_XIF_ETH_ADDR_SIZE] = {255, 255, 255, 255, 255, 255};

    if (length != sizeof(broadcast)) {
        buf_deref(buf, BUF_NORMAL);
        return EINVAL;
    }
    /* Loop back traffic addressed to this device or the Ethernet broadcast. */
    if (memcmp(destination, nif->hwlocal.adr.bytes, sizeof(broadcast)) &&
        memcmp(destination, broadcast, sizeof(broadcast))) {
        buf_deref(buf, BUF_NORMAL);
        return E_OK;
    }
    buf = eth_build_hdr(buf, nif, destination, type);
    if (!buf)
        return ENSMEM;
    type = eth_remove_hdr(buf);
    return if_input(nif, buf, 0, type);
}

static struct netif dummy_device = {
    .name = "en",
    .hwtype = HWTYPE_ETH,
    .mtu = PTOS_XIF_ETH_MTU_MAX,
    .hwlocal = {.len = PTOS_XIF_ETH_ADDR_SIZE, .adr.bytes = {2, 2, 3, 4, 5, 6}},
    .snd = {.maxqlen = XIF_DUMMYETH_QUEUE_LIMIT},
    .rcv = {.maxqlen = XIF_DUMMYETH_QUEUE_LIMIT},
    .output = dummy_output,
};

ULONG xif_dummyeth_start(void)
{
    ULONG id = ptos_xif_id(&dummy_device);

    if (id)
        return id;
    dummy_device.unit = if_getfreeunit(dummy_device.name);
    if (if_register(&dummy_device) != E_OK)
        return 0;
    ptos_xif_set_carrier(&dummy_device, TRUE);
    return ptos_xif_id(&dummy_device);
}

BOOL xif_dummyeth_stop(void)
{
    ptos_xif_set_carrier(&dummy_device, FALSE);
    return if_deregister(&dummy_device) == 1;
}
