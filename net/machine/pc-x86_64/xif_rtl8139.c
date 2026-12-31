/*
 * Adapted from FreeMiNT sys/sockets/xif/rtl8139.c and rtl8139.h,
 * upstream commit 07d4a591183a3a4485d3e36693c740e9d22d62e7.
 * The original Linux driver was written by Donald Becker (1997–2001)
 * and maintained by Jeff Garzik (copyright 2000, 2001).
 * The driver is distributed under the GNU General Public License.
 *
 * Copyright (c) 2001, Swedish Institute of Computer Science.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the Institute nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE INSTITUTE AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE INSTITUTE OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */
#include "emutos.h"
#include "biosext.h"
#include "gemerror.h"
#include "pci.h"
#include "ptos_xif.h"
#include "string.h"
#include "xif_rtl8139.h"
#include "../../../bios/arch/x86_64/pgtable.h"
#include "../../../bios/arch/x86_64/port_io.h"

#define RTL8139_IO_SIZE 256U
#define PCI_COMMAND_IO 0x0001U
#define PCI_BAR_IO 0x01U
#define PCI_BAR_IO_ADDR_MASK (~0x03U)
#define PCI_COMMAND_DRIVER_BITS (PCI_COMMAND_IO | PCI_COMMAND_BUS_MASTER | PCI_COMMAND_INTX_DISABLE)

#define RTL_MAC 0x00U
#define RTL_MULTICAST 0x08U
#define RTL_TX_STATUS 0x10U
#define RTL_TX_ADDRESS 0x20U
#define RTL_RX_ADDRESS 0x30U
#define RTL_COMMAND 0x37U
#define RTL_RX_CURSOR 0x38U
#define RTL_IRQ_MASK 0x3cU
#define RTL_IRQ_STATUS 0x3eU
#define RTL_TX_CONFIG 0x40U
#define RTL_RX_CONFIG 0x44U
#define RTL_RX_MISSED 0x4cU
#define RTL_MEDIA_STATUS 0x58U
#define RTL_CLOCK 0x5bU
#define RTL_MULTI_INTR 0x5cU

#define RTL_CMD_EMPTY 0x01U
#define RTL_CMD_TX 0x04U
#define RTL_CMD_RX 0x08U
#define RTL_CMD_RESET 0x10U
#define RTL_IRQ_PCI_ERROR 0x8000U
#define RTL_MEDIA_LINK_DOWN 0x04U

#define RTL_TX_HOST_OWNS 0x2000U
#define RTL_TX_UNDERRUN 0x4000U
#define RTL_TX_OK 0x8000U
#define RTL_TX_ABORTED 0x40000000U
#define RTL_TX_CLEAR_ABORT 0x01U
#define RTL_TX_DMA_BURST (6U << 8)
#define RTL_TX_FIFO_THRESHOLD ((256U << 11) & 0x003f0000U)

#define RTL_RX_OK 0x01U
#define RTL_RX_ERROR_MASK 0x3eU
#define RTL_RX_DMA_IN_PROGRESS 0xfff0U
#define RTL_RX_ACCEPT_PHYSICAL 0x02U
#define RTL_RX_ACCEPT_MULTICAST 0x04U
#define RTL_RX_ACCEPT_BROADCAST 0x08U
#define RTL_RX_NO_WRAP 0x80U
#define RTL_RX_RING_32K (1U << 12)
#define RTL_RX_DMA_BURST (6U << 8)
#define RTL_RX_FIFO_THRESHOLD (6U << 13)

#define RTL_RESET_POLLS 10000U
#define RTL_RX_BUDGET 4U
#define RTL_TX_SLOTS 4U
#define RTL_TX_BYTES 1536U
#define RTL_RX_RING_BYTES 32768U
#define RTL_RX_CURSOR_BIAS 16U
#define RTL_RX_WRAP_PAD 2048U
#define RTL_RX_PREFIX_BYTES 4U
#define RTL_FCS_BYTES 4U
#define RTL_MIN_FRAME_BYTES 60U
#define RTL_MAX_FRAME_BYTES (PTOS_XIF_ETH_HEADER_SIZE + PTOS_XIF_ETH_MTU_MAX)

_Static_assert(RTL_TX_BYTES >= RTL_MAX_FRAME_BYTES, "RTL8139 TX bounce buffer size");
_Static_assert(RTL_RX_WRAP_PAD >= RTL_MAX_FRAME_BYTES + RTL_FCS_BYTES + RTL_RX_PREFIX_BYTES,
               "RTL8139 RX spill buffer size");

/* The chip can spill one packet past the end in no-wrap mode. The static
 * DMA buffers stay reserved even if the device refuses to reset. */
static UBYTE receive_ring[RTL_RX_RING_BYTES + RTL_RX_CURSOR_BIAS + RTL_RX_WRAP_PAD]
    __attribute__((aligned(256)));
static UBYTE transmit_buffers[RTL_TX_SLOTS][RTL_TX_BYTES] __attribute__((aligned(16)));

static struct rtl8139_device {
    struct netif interface;
    PCI_HANDLE handle;
    UWORD io, saved_command, rx_cursor;
    unsigned tx_next, tx_posted;
    BOOL claimed, running;
} device;

static BOOL write_pci_command(UWORD value)
{
    UWORD readback;

    return pci_write_config_word(device.handle, PCI_CONFIG_COMMAND, value) == PCI_SUCCESSFUL &&
           pci_read_config_word(device.handle, PCI_CONFIG_COMMAND, &readback) == PCI_SUCCESSFUL &&
           ((readback ^ value) & PCI_COMMAND_DRIVER_BITS) == 0;
}

static UWORD polled_command(void)
{
    return (device.saved_command & ~PCI_COMMAND_BUS_MASTER) | PCI_COMMAND_IO | PCI_COMMAND_INTX_DISABLE;
}

static BOOL reset_chip(void)
{
    unsigned i;

    port_outw(device.io + RTL_IRQ_MASK, 0);
    port_outb(device.io + RTL_COMMAND, RTL_CMD_RESET);
    for (i = 0; i < RTL_RESET_POLLS; i++) {
        if (!(port_inb(device.io + RTL_COMMAND) & (RTL_CMD_RESET | RTL_CMD_RX | RTL_CMD_TX))) {
            port_outw(device.io + RTL_IRQ_STATUS, UINT16_MAX);
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL link_up(void)
{
    return !(port_inb(device.io + RTL_MEDIA_STATUS) & RTL_MEDIA_LINK_DOWN);
}

static BOOL dma_address(const void *buffer, ULONG length, ULONG *out)
{
    UQUAD address;

    if (!x86_64_kernel_image_phys(buffer, length, &address) || address > UINT32_MAX - (length - 1U))
        return FALSE;
    *out = (ULONG)address;
    return TRUE;
}

static long _cdecl output_frame(struct netif *nif, BUF *buf, const char *destination, short length, short type)
{
    unsigned slot = device.tx_next, bit = 1U << slot;
    ULONG status, bytes, padded;
    LONG result = EUNDEV;

    if (!device.running || !link_up()) {
        ptos_xif_set_carrier(nif, FALSE);
        goto release;
    }
    status = port_inl(device.io + RTL_TX_STATUS + slot * 4U);
    if ((device.tx_posted & bit) && (!(status & RTL_TX_HOST_OWNS) ||
        !(status & (RTL_TX_OK | RTL_TX_UNDERRUN | RTL_TX_ABORTED)))) {
        result = EAGAIN;
        goto release;
    }
    if (length != PTOS_XIF_ETH_ADDR_SIZE) {
        result = EINVAL;
        goto release;
    }
    buf = eth_build_hdr(buf, nif, destination, type);
    if (!buf)
        return ENSMEM;
    bytes = buf->dend - buf->dstart;
    padded = bytes < RTL_MIN_FRAME_BYTES ? RTL_MIN_FRAME_BYTES : bytes;
    memcpy(transmit_buffers[slot], buf->dstart, bytes);
    memset(transmit_buffers[slot] + bytes, 0, padded - bytes);
    if (status & RTL_TX_ABORTED)
        port_outl(device.io + RTL_TX_CONFIG, RTL_TX_DMA_BURST | RTL_TX_CLEAR_ABORT);
    /* Publish the complete frame before handing the slot to the device. */
    __asm__ volatile("" : : : "memory");
    port_outl(device.io + RTL_TX_STATUS + slot * 4U, RTL_TX_FIFO_THRESHOLD | padded);
    device.tx_posted |= bit;
    device.tx_next = (slot + 1U) % RTL_TX_SLOTS;
    result = E_OK;

release:
    buf_deref(buf, BUF_NORMAL);
    return result;
}

BOOL xif_rtl8139_stop(void)
{
    if (!device.claimed)
        return TRUE;
    device.running = FALSE;
    ptos_xif_set_carrier(&device.interface, FALSE);
    port_outw(device.io + RTL_IRQ_MASK, 0);
    port_outb(device.io + RTL_COMMAND, 0);
    if (!write_pci_command(polled_command()) || !reset_chip())
        return FALSE;
    if (ptos_xif_id(&device.interface) && !if_deregister(&device.interface))
        return FALSE;
    if (!write_pci_command(device.saved_command))
        return FALSE;
    device.claimed = FALSE;
    return TRUE;
}

ULONG xif_rtl8139_start(void)
{
    ULONG bar, rx_dma, tx_dma;
    unsigned i;
    UBYTE mac_bits = 0;

    if (device.claimed || pci_find_device(RTL8139_VENDOR, RTL8139_DEVICE, 0, &device.handle) != PCI_SUCCESSFUL)
        return 0;
    if (pci_read_config_long(device.handle, PCI_CONFIG_BAR0, &bar) != PCI_SUCCESSFUL || !(bar & PCI_BAR_IO))
        return 0;
    bar &= PCI_BAR_IO_ADDR_MASK;
    if (bar < RTL8139_IO_SIZE || (bar & (RTL8139_IO_SIZE - 1U)) || bar > UINT16_MAX - RTL8139_IO_SIZE + 1U ||
        !dma_address(receive_ring, sizeof(receive_ring), &rx_dma) ||
        !dma_address(transmit_buffers, sizeof(transmit_buffers), &tx_dma) ||
        pci_read_config_word(device.handle, PCI_CONFIG_COMMAND, &device.saved_command) != PCI_SUCCESSFUL)
        return 0;
    device.io = (UWORD)bar;
    if (!write_pci_command(polled_command())) {
        write_pci_command(device.saved_command);
        return 0;
    }
    device.claimed = TRUE;
    port_outb(device.io + RTL_CLOCK, 'R');
    if (!reset_chip())
        goto failed;

    for (i = 0; i < PTOS_XIF_ETH_ADDR_SIZE; i++) {
        device.interface.hwlocal.adr.bytes[i] = port_inb(device.io + RTL_MAC + i);
        mac_bits |= device.interface.hwlocal.adr.bytes[i];
    }
    if (!mac_bits || (device.interface.hwlocal.adr.bytes[0] & 1U))
        goto failed;
    device.rx_cursor = 0;
    device.tx_next = device.tx_posted = 0;
    port_outl(device.io + RTL_RX_ADDRESS, rx_dma);
    for (i = 0; i < RTL_TX_SLOTS; i++)
        port_outl(device.io + RTL_TX_ADDRESS + i * 4U, tx_dma + i * RTL_TX_BYTES);
    port_outl(device.io + RTL_MULTICAST, UINT32_MAX);
    port_outl(device.io + RTL_MULTICAST + 4U, UINT32_MAX);
    port_outb(device.io + RTL_COMMAND, RTL_CMD_RX | RTL_CMD_TX);
    port_outl(device.io + RTL_RX_CONFIG, RTL_RX_RING_32K | RTL_RX_NO_WRAP | RTL_RX_DMA_BURST |
              RTL_RX_FIFO_THRESHOLD | RTL_RX_ACCEPT_PHYSICAL | RTL_RX_ACCEPT_MULTICAST | RTL_RX_ACCEPT_BROADCAST);
    port_outl(device.io + RTL_TX_CONFIG, RTL_TX_DMA_BURST);
    port_outl(device.io + RTL_RX_MISSED, 0);
    port_outw(device.io + RTL_MULTI_INTR, port_inw(device.io + RTL_MULTI_INTR) & 0xf000U);
    if (!write_pci_command(polled_command() | PCI_COMMAND_BUS_MASTER))
        goto failed;

    strcpy(device.interface.name, "rtl");
    device.interface.unit = if_getfreeunit(device.interface.name);
    device.interface.hwtype = HWTYPE_ETH;
    device.interface.hwlocal.len = PTOS_XIF_ETH_ADDR_SIZE;
    device.interface.mtu = PTOS_XIF_ETH_MTU_MAX;
    device.interface.rcv.maxqlen = RTL_RX_BUDGET;
    device.interface.output = output_frame;
    if (if_register(&device.interface) != E_OK)
        goto failed;
    device.running = TRUE;
    ptos_xif_set_carrier(&device.interface, link_up());
    return ptos_xif_id(&device.interface);

failed:
    xif_rtl8139_stop();
    return 0;
}

enum receive_result {
    RECEIVE_PENDING,
    RECEIVE_CONSUMED,
    RECEIVE_INVALID,
};

static enum receive_result receive_record(struct netif *interface, const UBYTE *record, UWORD *cursor)
{
    ULONG header, length;
    BUF *buf;

    memcpy(&header, record, sizeof(header));
    length = header >> 16;
    if (length == RTL_RX_DMA_IN_PROGRESS)
        return RECEIVE_PENDING;
    if (length < RTL_FCS_BYTES || length > RTL_RX_WRAP_PAD)
        return RECEIVE_INVALID;
    if (length >= PTOS_XIF_ETH_HEADER_SIZE + RTL_FCS_BYTES && length <= RTL_MAX_FRAME_BYTES + RTL_FCS_BYTES &&
        (header & (RTL_RX_OK | RTL_RX_ERROR_MASK)) == RTL_RX_OK) {
        buf = buf_alloc(length - RTL_FCS_BYTES, 0, BUF_NORMAL);
        if (buf) {
            memcpy(buf->dstart, record + RTL_RX_PREFIX_BYTES, length - RTL_FCS_BYTES);
            buf->dend += length - RTL_FCS_BYTES;
            ptos_xif_input_frame(interface, buf);
        }
    }
    /* Oversized and errored packets can still have a reclaimable record. */
    *cursor = (UWORD)((*cursor + length + RTL_RX_PREFIX_BYTES + 3U) & ~3U);
    return RECEIVE_CONSUMED;
}

BOOL xif_rtl8139_poll(void)
{
    unsigned work;
    UWORD interrupts;

    if (!device.running)
        return FALSE;
    ptos_xif_set_carrier(&device.interface, link_up());
    interrupts = port_inw(device.io + RTL_IRQ_STATUS);
    if (interrupts & RTL_IRQ_PCI_ERROR)
        goto failed;
    for (work = 0; work < RTL_RX_BUDGET; work++) {
        const UBYTE *record = receive_ring + (device.rx_cursor & (RTL_RX_RING_BYTES - 1U));
        enum receive_result result;

        if (port_inb(device.io + RTL_COMMAND) & RTL_CMD_EMPTY)
            break;
        /* Read the record only after observing the device cursor. */
        __asm__ volatile("" : : : "memory");
        result = receive_record(&device.interface, record, &device.rx_cursor);
        if (result == RECEIVE_PENDING)
            break;
        if (result == RECEIVE_INVALID)
            goto failed;
        __asm__ volatile("" : : : "memory");
        port_outw(device.io + RTL_RX_CURSOR, (UWORD)(device.rx_cursor - RTL_RX_CURSOR_BIAS));
    }
    port_outw(device.io + RTL_IRQ_STATUS, interrupts);
    return work == RTL_RX_BUDGET;

failed:
    xif_rtl8139_stop();
    return FALSE;
}

#define RX_CHECK(expr) do { if (!(expr)) panic("RTL8139 receive fixture: %s", #expr); } while (0)

void xif_rtl8139_probe_rx_records(void)
{
    struct netif interface = {
        .name = "rtlrx", .hwtype = HWTYPE_ETH, .mtu = PTOS_XIF_ETH_MTU_MAX,
        .hwlocal = {.len = PTOS_XIF_ETH_ADDR_SIZE, .adr.bytes = {2, 0, 0, 0, 0, 1}},
        .rcv = {.maxqlen = 1},
    };
    UBYTE record[RTL_RX_PREFIX_BYTES + RTL_RX_WRAP_PAD] = {0};
    ULONG length = RTL_MAX_FRAME_BYTES + RTL_FCS_BYTES + 1U;
    ULONG header = (length << 16) | RTL_RX_OK;
    UWORD cursor = RTL_RX_RING_BYTES - RTL_RX_PREFIX_BYTES, next;
    ULONG id;
    BUF *buf;

    RX_CHECK(if_register(&interface) == E_OK);
    id = ptos_xif_id(&interface);
    next = (UWORD)((cursor + RTL_RX_PREFIX_BYTES + length + 3U) & ~3U);
    memcpy(record, &header, sizeof(header));
    RX_CHECK(receive_record(&interface, record, &cursor) == RECEIVE_CONSUMED);
    RX_CHECK(cursor == next && !ptos_xif_recv(id));

    header = (RTL_RX_DMA_IN_PROGRESS << 16);
    memcpy(record, &header, sizeof(header));
    RX_CHECK(receive_record(&interface, record, &cursor) == RECEIVE_PENDING && cursor == next);
    header = ((RTL_RX_WRAP_PAD + 1U) << 16) | RTL_RX_OK;
    memcpy(record, &header, sizeof(header));
    RX_CHECK(receive_record(&interface, record, &cursor) == RECEIVE_INVALID && cursor == next);

    header = ((RTL_MIN_FRAME_BYTES + RTL_FCS_BYTES) << 16) | RTL_RX_OK;
    memcpy(record, &header, sizeof(header));
    record[RTL_RX_PREFIX_BYTES + 12U] = PKTYPE_ARP >> 8;
    record[RTL_RX_PREFIX_BYTES + 13U] = (UBYTE)PKTYPE_ARP;
    RX_CHECK(receive_record(&interface, record, &cursor) == RECEIVE_CONSUMED);
    RX_CHECK(cursor == next + RTL_RX_PREFIX_BYTES + RTL_MIN_FRAME_BYTES + RTL_FCS_BYTES);
    buf = ptos_xif_recv(id);
    RX_CHECK(buf && buf->dend - buf->dstart == RTL_MIN_FRAME_BYTES);
    RX_CHECK(!memcmp(buf->dstart, record + RTL_RX_PREFIX_BYTES, RTL_MIN_FRAME_BYTES));
    buf_deref(buf, BUF_NORMAL);
    RX_CHECK(if_deregister(&interface) == 1);
}
