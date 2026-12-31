/* Exercise FreeMiNT RTL8139 on a private QEMU Ethernet hub. GPL v2 or later. */
#include "emutos.h"
#include "biosext.h"
#include "gemerror.h"
#include "pci.h"
#include "ptos_xif_core.h"
#include "string.h"
#include "virtio_net.h"
#include "xif_rtl8139.h"

#define CHECK(expr) do { if (!(expr)) panic("RTL8139 fixture: %s", #expr); } while (0)
#define RTL8139_PROBE_POLLS 10000U
#define RTL8139_PROBE_FRAME 1414U
#define ETHERNET_MIN_FRAME 60U
#define RTL8139_PROBE_BURST 25U /* Advance beyond the 32 KiB RX ring. */

static void exchange(ULONG sender, ULONG receiver, const UBYTE *source, const UBYTE *target, UWORD length, UBYTE marker)
{
    UBYTE expected[RTL8139_PROBE_FRAME];
    UWORD wire_length = length < ETHERNET_MIN_FRAME ? ETHERNET_MIN_FRAME : length;
    BUF *buf;
    unsigned attempt;
    LONG result = EAGAIN;

    CHECK(length >= PTOS_XIF_ETH_HEADER_SIZE && wire_length <= sizeof(expected));
    memset(expected, marker, length);
    memset(expected + length, 0, wire_length - length);
    memcpy(expected, target, PTOS_XIF_ETH_ADDR_SIZE);
    memcpy(expected + PTOS_XIF_ETH_ADDR_SIZE, source, PTOS_XIF_ETH_ADDR_SIZE);
    expected[12] = PKTYPE_ARP >> 8;
    expected[13] = (UBYTE)PKTYPE_ARP;
    for (attempt = 0; attempt < RTL8139_PROBE_POLLS && result == EAGAIN; attempt++) {
        buf = buf_alloc(length, 0, BUF_NORMAL);
        CHECK(buf);
        memcpy(buf->dstart, expected, length);
        buf->dend += length;
        result = ptos_xif_send_frame(sender, buf);
        xif_rtl8139_poll();
        virtio_net_poll();
    }
    CHECK(result == E_OK);
    for (attempt = 0; attempt < RTL8139_PROBE_POLLS; attempt++) {
        xif_rtl8139_poll();
        virtio_net_poll();
        buf = ptos_xif_recv(receiver);
        if (buf) {
            CHECK(buf->dend - buf->dstart == wire_length && !memcmp(buf->dstart, expected, wire_length));
            buf_deref(buf, BUF_NORMAL);
            return;
        }
    }
    panic("RTL8139 fixture: Ethernet receive timed out");
}

void xif_rtl8139_probe(void)
{
    static const UBYTE multicast[] = {0x33, 0x33, 0, 0, 0, 1};
    const UWORD driver_bits = PCI_COMMAND_BUS_MASTER | PCI_COMMAND_INTX_DISABLE;
    PCI_HANDLE handle;
    UWORD original, command;
    struct ptos_xif_info rtl_info, peer_info;
    ULONG rtl, peer, replacement;
    unsigned i;

    if (pci_find_device(RTL8139_VENDOR, RTL8139_DEVICE, 0, &handle) == PCI_DEVICE_NOT_FOUND)
        return;                        /* The main suite requires the wire-test receipt. */
    CHECK(pci_read_config_word(handle, PCI_CONFIG_COMMAND, &original) == PCI_SUCCESSFUL);
    rtl = xif_rtl8139_start();
    CHECK(rtl && pci_read_config_word(handle, PCI_CONFIG_COMMAND, &command) == PCI_SUCCESSFUL);
    CHECK((command & driver_bits) == driver_bits);
    peer = virtio_net_start(0);
    CHECK(peer && peer != rtl);
    CHECK(ptos_xif_get(rtl, &rtl_info) && rtl_info.carrier && !strcmp(rtl_info.name, "rtl"));
    CHECK(ptos_xif_get(peer, &peer_info) && peer_info.carrier);
    CHECK(peer_info.mtu >= RTL8139_PROBE_FRAME - PTOS_XIF_ETH_HEADER_SIZE);
    exchange(rtl, peer, rtl_info.address, peer_info.address, 60, 0x19);
    for (i = 0; i < RTL8139_PROBE_BURST; i++)
        exchange(peer, rtl, peer_info.address, rtl_info.address, RTL8139_PROBE_FRAME, i);
    exchange(peer, rtl, peer_info.address, multicast, 60, 0x86);
    for (i = 0; i < 6; i++)
        exchange(rtl, peer, rtl_info.address, peer_info.address, ETHERNET_MIN_FRAME, 0x60 + i);
    /* All slots contain a previous full frame. The short frame must replace
     * the old tail with zeroes before the adapter reads it. */
    exchange(rtl, peer, rtl_info.address, peer_info.address, 42, 0x21);
    CHECK(xif_rtl8139_stop() && !ptos_xif_get(rtl, &rtl_info));
    CHECK(pci_read_config_word(handle, PCI_CONFIG_COMMAND, &command) == PCI_SUCCESSFUL && command == original);
    replacement = xif_rtl8139_start();
    CHECK(replacement > rtl && ptos_xif_get(replacement, &rtl_info) && rtl_info.carrier);
    exchange(peer, replacement, peer_info.address, rtl_info.address, 60, 0x93);
    CHECK(xif_rtl8139_stop() && !ptos_xif_get(replacement, &rtl_info));
    CHECK(pci_read_config_word(handle, PCI_CONFIG_COMMAND, &command) == PCI_SUCCESSFUL && command == original);
    CHECK(virtio_net_stop(0) && !ptos_xif_get(peer, &peer_info));
    xif_rtl8139_probe_rx_records();
    kprintf("native XIF FreeMiNT RTL8139 PCI Ethernet: PASS\r\n");
}
