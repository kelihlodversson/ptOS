/*
 * ucd_xhci.c - xHCI USB host controller driver
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */

#define ENABLE_KDEBUG

#include "usb_global.h"
#include "usb.h"
#include "usb_api.h"
#include "usb_io.h"
#include "xhci_platform.h"
#include "endian.h"
#include "biosext.h"
#include "ucd_xhci.h"
#include "xhci_hw.h"

typedef char xhci_trb_size_check[(sizeof(xhci_trb_t) == 16U) ? 1 : -1];
typedef char xhci_qword_size_check[(sizeof(xhci_qword_t) == 8U) ? 1 : -1];
typedef char xhci_erst_entry_size_check[(sizeof(xhci_erst_entry_t) == 16U) ? 1 : -1];

struct xhci_priv {
    xhci_platform_t platform;
    BOOL ac64;
    UQUAD cmd_dma;
    UQUAD event_dma;
    UQUAD dcbaa_dma;
    UQUAD erst_dma;
    volatile UBYTE *doorbell;
    volatile UBYTE *cap_base;
    volatile UBYTE *op_base;
    volatile UBYTE *rt_base;
    UWORD max_slots;
    UWORD max_ports;
    UWORD slots_enabled;
};

static long xhci_open(struct ucdif *u);
static long xhci_close(struct ucdif *u);
static long xhci_ioctl(struct ucdif *u, short cmd, long arg);
static long xhci_lowlevel_init(struct xhci_priv *priv);

static char xhci_lname[] = "xHCI USB driver\0";
static struct usb_device *root_hub_dev = NULL;
static struct xhci_priv xhci_local;
static struct ucdif xhci_uif =
{
    0,
    USB_API_VERSION,
    USB_CONTRLL,
    xhci_lname,
    "xhci",
    0,
    0,
    xhci_open,
    xhci_close,
    0,
    xhci_ioctl,
    0,
    (long *)&xhci_local
};

static long xhci_open(struct ucdif *u)
{
    (void)u;
    return E_OK;
}

static long xhci_close(struct ucdif *u)
{
    (void)u;
    return E_OK;
}

static UBYTE xhci_readb(volatile UBYTE *base, ULONG offset)
{
    return readb(base + offset);
}

static ULONG xhci_readl(volatile UBYTE *base, ULONG offset)
{
    return le2cpu32(readl(base + offset));
}

static void xhci_writel(volatile UBYTE *base, ULONG offset, ULONG value)
{
    writel(cpu2le32(value), base + offset);
}

/* 64-bit registers: write the low dword first, then the high dword --
 * per the xHCI spec, write order is irrelevant on implementations that
 * ignore the high dword, and mandatory (low first) on ones that don't. */
static void xhci_writeq(volatile UBYTE *base, ULONG offset, UQUAD address)
{
    xhci_writel(base, offset, (ULONG)address);
    xhci_writel(base, offset + 4UL, (ULONG)(address >> 32));
}

static BOOL xhci_wait_clear(volatile UBYTE *base, ULONG offset, ULONG mask, ULONG timeout_us)
{
    ULONG waited;

    waited = 0UL;
    while (xhci_readl(base, offset) & mask) {
        if (waited >= timeout_us)
            return FALSE;
        udelay(10UL);
        waited += 10UL;
    }
    return TRUE;
}

static BOOL xhci_wait_set(volatile UBYTE *base, ULONG offset, ULONG mask, ULONG timeout_us)
{
    ULONG waited;

    waited = 0UL;
    while (!(xhci_readl(base, offset) & mask)) {
        if (waited >= timeout_us)
            return FALSE;
        udelay(10UL);
        waited += 10UL;
    }
    return TRUE;
}

/*
 * Reset sequence per xHCI spec section 4.2, verified against U-Boot's
 * xhci_reset(): halt if running, then reset, then wait for CNR to clear.
 * Besides USBCMD (to trigger and, via RESET, poll the reset itself) and
 * USBSTS (to poll HALT/CNR), no doorbell or other operational register
 * may be touched until CNR clears -- xhci_lowlevel_init() only starts
 * programming DCBAAP/CRCR/CONFIG/etc. after this function returns TRUE.
 */
static BOOL xhci_hw_reset(struct xhci_priv *priv)
{
    ULONG cmd;

    if (!(xhci_readl(priv->op_base, XHCI_OP_USBSTS) & XHCI_STS_HALT)) {
        cmd = xhci_readl(priv->op_base, XHCI_OP_USBCMD);
        cmd &= ~XHCI_CMD_RUN;
        xhci_writel(priv->op_base, XHCI_OP_USBCMD, cmd);
    }

    if (!xhci_wait_set(priv->op_base, XHCI_OP_USBSTS, XHCI_STS_HALT, XHCI_HALT_TIMEOUT_US)) {
        KINFO(("xhci: timed out waiting for HALT before reset\n"));
        return FALSE;
    }

    cmd = xhci_readl(priv->op_base, XHCI_OP_USBCMD);
    cmd |= XHCI_CMD_RESET;
    xhci_writel(priv->op_base, XHCI_OP_USBCMD, cmd);

    if (!xhci_wait_clear(priv->op_base, XHCI_OP_USBCMD, XHCI_CMD_RESET, XHCI_RESET_TIMEOUT_US)) {
        KINFO(("xhci: timed out waiting for RESET to self-clear\n"));
        return FALSE;
    }

    if (!xhci_wait_clear(priv->op_base, XHCI_OP_USBSTS, XHCI_STS_CNR, XHCI_RESET_TIMEOUT_US)) {
        KINFO(("xhci: timed out waiting for CNR to clear\n"));
        return FALSE;
    }

    return TRUE;
}

static xhci_qword_t xhci_dcbaa[XHCI_MAX_SLOTS_ENABLED + 1U] __aligned(XHCI_DMA_ALIGN);
static xhci_trb_t xhci_cmd_ring[XHCI_TRBS_PER_SEGMENT] __aligned(XHCI_DMA_ALIGN);
static xhci_trb_t xhci_event_ring[XHCI_TRBS_PER_SEGMENT] __aligned(XHCI_DMA_ALIGN);
static xhci_erst_entry_t xhci_erst __aligned(XHCI_DMA_ALIGN);
static xhci_qword_t xhci_scratchpad_array[XHCI_MAX_SCRATCHPAD_BUFS] __aligned(XHCI_DMA_ALIGN);
static UBYTE xhci_scratchpad_bufs[XHCI_MAX_SCRATCHPAD_BUFS][XHCI_PAGE_SIZE] __aligned(XHCI_PAGE_SIZE);

static BOOL xhci_dma(struct xhci_priv *priv, const void *buf, ULONG size, ULONG align, UQUAD *addr)
{
    if (!xhci_platform_dma(buf, size, addr) || (*addr & (align - 1)))
        return FALSE;
    return priv->ac64 || (*addr <= UINT32_MAX && size - 1 <= UINT32_MAX - *addr);
}

static void xhci_store_address(xhci_qword_t *entry, UQUAD address)
{
    entry->lo = cpu2le32((ULONG)address);
    entry->hi = cpu2le32((ULONG)(address >> 32));
}

static BOOL xhci_in_bar(const struct xhci_priv *priv, ULONG start, ULONG size)
{
    return start <= priv->platform.length && size <= priv->platform.length - start;
}

static BOOL xhci_get_layout(struct xhci_priv *priv)
{
    ULONG caplength, rtsoff, dboff, hcc;
    ULONG hcs1;

    if (!xhci_in_bar(priv, 0, XHCI_CAP_RTSOFF + 4U))
        return FALSE;

    priv->cap_base = priv->platform.mmio;
    caplength = xhci_readb(priv->cap_base, XHCI_CAP_CAPLENGTH);
    if (caplength < 0x20U || (caplength & 3))
        return FALSE;

    hcs1 = xhci_readl(priv->cap_base, XHCI_CAP_HCSPARAMS1);
    priv->max_ports = XHCI_HCS1_MAX_PORTS(hcs1);
    priv->max_slots = XHCI_HCS1_MAX_SLOTS(hcs1);
    rtsoff = xhci_readl(priv->cap_base, XHCI_CAP_RTSOFF) & ~0x1fUL;
    dboff = xhci_readl(priv->cap_base, XHCI_CAP_DBOFF) & ~3UL;
    if (!priv->max_slots || !priv->max_ports ||
        !xhci_in_bar(priv, caplength, XHCI_OP_PORTSC(priv->max_ports - 1U) + 4U) ||
        !xhci_in_bar(priv, rtsoff, XHCI_RT_IR0_ERDP + 8U) ||
        !xhci_in_bar(priv, dboff, 4))
        return FALSE;

    priv->op_base = priv->cap_base + caplength;
    priv->rt_base = priv->cap_base + rtsoff;
    priv->doorbell = priv->cap_base + dboff;
    hcc = xhci_readl(priv->cap_base, XHCI_CAP_HCCPARAMS1);
    priv->ac64 = (hcc & XHCI_HCC_AC64) != 0;
    return TRUE;
}

static BOOL xhci_take_ownership(struct xhci_priv *priv)
{
    ULONG pos = XHCI_HCC_XECP(xhci_readl(priv->cap_base, XHCI_CAP_HCCPARAMS1));

    while (pos) {
        ULONG cap, next;

        if (!xhci_in_bar(priv, pos, 4))
            return FALSE;
        cap = xhci_readl(priv->cap_base, pos);
        if ((cap & 0xffU) == XHCI_EXT_CAP_LEGACY) {
            if (!xhci_in_bar(priv, pos, 8))
                return FALSE;
            writeb(1, priv->cap_base + pos + XHCI_LEGACY_OS_OWNED);
            if (!xhci_wait_clear(priv->cap_base, pos, XHCI_LEGACY_BIOS_OWNED,
                                 XHCI_HANDOFF_TIMEOUT_US))
                return FALSE;
            /* Disable legacy SMI enables without clearing pending W1C bits. */
            xhci_writel(priv->cap_base, pos + XHCI_LEGACY_CONTROL, 0);
            return TRUE;
        }
        next = XHCI_EXT_CAP_NEXT(cap);
        if (!next)
            break;
        pos += next;
    }
    return TRUE;
}

/* CONFIG.MaxSlotsEn is capped at XHCI_MAX_SLOTS_ENABLED regardless of what
 * the hardware reports, so the statically-sized DCBAA/context tables never
 * need to grow at runtime -- the spec permits enabling fewer slots than
 * the hardware maximum. */
static void xhci_configure_slots(struct xhci_priv *priv)
{
    priv->slots_enabled = priv->max_slots < XHCI_MAX_SLOTS_ENABLED
        ? priv->max_slots : XHCI_MAX_SLOTS_ENABLED;

    KINFO(("xhci: %u slots available, %u enabled\n", priv->max_slots, priv->slots_enabled));

    xhci_writel(priv->op_base, XHCI_OP_CONFIG, (ULONG)priv->slots_enabled);
}

static void xhci_init_dcbaa(void)
{
    memset(xhci_dcbaa, 0, sizeof(xhci_dcbaa));
    flush_data_cache(xhci_dcbaa, sizeof(xhci_dcbaa));
}

/*
 * Single-segment Command Ring, closed into a loop by a Link TRB. Per the
 * xHCI spec (4.11.1.1, "All components of all Command and Transfer TRBs
 * shall be initialized to 0") and verified against U-Boot's
 * xhci_link_segments(): the Link TRB's own Cycle bit stays 0 at init --
 * only its Type field and the Toggle Cycle control bit are set. The
 * ring's initial producer cycle state (1) is written separately, into
 * CRCR itself, not into any TRB.
 */
static void xhci_init_command_ring(struct xhci_priv *priv)
{
    xhci_trb_t *link = &xhci_cmd_ring[XHCI_TRBS_PER_SEGMENT - 1U];

    memset(xhci_cmd_ring, 0, sizeof(xhci_cmd_ring));
    link->param_lo = cpu2le32((ULONG)priv->cmd_dma);
    link->param_hi = cpu2le32((ULONG)(priv->cmd_dma >> 32));
    link->control = cpu2le32(XHCI_TRB_TYPE(XHCI_TRB_TYPE_LINK) | XHCI_TRB_LINK_TOGGLE);
    flush_data_cache(xhci_cmd_ring, sizeof(xhci_cmd_ring));
    xhci_writeq(priv->op_base, XHCI_OP_CRCR, priv->cmd_dma | 1U);
}

/*
 * Single-segment Event Ring. Unlike the Command Ring, the Event Ring has
 * no Link TRB -- the hardware walks segments through the ERST, not
 * in-ring links (verified: U-Boot's xhci_ring_alloc() call for the event
 * ring passes link_trbs=false). Write order matters: ERDP and ERSTSZ
 * must be valid before ERSTBA is written, since writing ERSTBA arms the
 * ring.
 */
static void xhci_init_event_ring(struct xhci_priv *priv)
{
    memset(xhci_event_ring, 0, sizeof(xhci_event_ring));
    flush_data_cache(xhci_event_ring, sizeof(xhci_event_ring));

    xhci_erst.seg_addr_lo = cpu2le32((ULONG)priv->event_dma);
    xhci_erst.seg_addr_hi = cpu2le32((ULONG)(priv->event_dma >> 32));
    xhci_erst.seg_size = cpu2le32(XHCI_TRBS_PER_SEGMENT);
    xhci_erst.rsvd = 0;
    flush_data_cache(&xhci_erst, sizeof(xhci_erst));

    xhci_writeq(priv->rt_base, XHCI_RT_IR0_ERDP, priv->event_dma);
    xhci_writel(priv->rt_base, XHCI_RT_IR0_ERSTSZ, 1);
    xhci_writeq(priv->rt_base, XHCI_RT_IR0_ERSTBA, priv->erst_dma);
}

/*
 * HCSPARAMS2's Max Scratchpad Buffers field tells the driver how many
 * page-sized buffers the controller needs for internal use; if nonzero,
 * DCBAA[0] must point to an array of their addresses (xHCI spec 4.20,
 * verified against U-Boot's xhci_scratchpad_alloc()). PAGESIZE's lowest
 * set bit gives the actual page size as 4096 << bit_index -- this
 * driver's static buffers are sized for exactly 4096, so any other
 * reported page size is a clean failure rather than a silent
 * mis-sized allocation.
 */
static BOOL xhci_init_scratchpad(struct xhci_priv *priv)
{
    ULONG hcs2 = xhci_readl(priv->cap_base, XHCI_CAP_HCSPARAMS2);
    ULONG count = XHCI_HCS2_MAX_SCRATCHPAD(hcs2);
    ULONG i;
    UQUAD addr;

    if (!count)
        return TRUE;
    if (count > XHCI_MAX_SCRATCHPAD_BUFS ||
        !(xhci_readl(priv->op_base, XHCI_OP_PAGESIZE) & 1U))
        return FALSE;

    for (i = 0; i < count; i++) {
        if (!xhci_dma(priv, xhci_scratchpad_bufs[i], XHCI_PAGE_SIZE, XHCI_PAGE_SIZE, &addr))
            return FALSE;
        xhci_store_address(&xhci_scratchpad_array[i], addr);
    }
    flush_data_cache(xhci_scratchpad_bufs, count * XHCI_PAGE_SIZE);
    flush_data_cache(xhci_scratchpad_array, count * sizeof(xhci_qword_t));
    if (!xhci_dma(priv, xhci_scratchpad_array, sizeof(xhci_scratchpad_array), 64, &addr))
        return FALSE;
    xhci_store_address(&xhci_dcbaa[0], addr);
    flush_data_cache(xhci_dcbaa, sizeof(xhci_dcbaa));
    return TRUE;
}

static BOOL xhci_hw_start(struct xhci_priv *priv)
{
    ULONG cmd;

    cmd = xhci_readl(priv->op_base, XHCI_OP_USBCMD);
    cmd |= XHCI_CMD_RUN;
    xhci_writel(priv->op_base, XHCI_OP_USBCMD, cmd);

    return xhci_wait_clear(priv->op_base, XHCI_OP_USBSTS, XHCI_STS_HALT, XHCI_HALT_TIMEOUT_US);
}

static void xhci_trace_ports(struct xhci_priv *priv)
{
    unsigned port;
    unsigned count = priv->max_ports < XHCI_MAX_PORTS_TRACED
        ? priv->max_ports : XHCI_MAX_PORTS_TRACED;

    KINFO(("xhci: %u root hub ports\n", priv->max_ports));
    for (port = 0; port < count; port++) {
        ULONG value = xhci_readl(priv->op_base, XHCI_OP_PORTSC(port));
        unsigned speed = (value & XHCI_PORTSC_SPEED_MASK) >> XHCI_PORTSC_SPEED_SHIFT;

        KINFO(("xhci: port %u: connect=%u enabled=%u speed=%u\n",
               port + 1, (value & XHCI_PORTSC_CCS) != 0,
               (value & XHCI_PORTSC_PED) != 0, speed));
    }
}

static BOOL xhci_command_probe(struct xhci_priv *priv)
{
    ULONG waited, index = 0;
    xhci_trb_t *command = &xhci_cmd_ring[0];

    command->control = cpu2le32(XHCI_TRB_TYPE(XHCI_TRB_TYPE_CMD_NOOP) | XHCI_TRB_CYCLE);
    flush_data_cache(command, sizeof(*command));
    xhci_writel(priv->doorbell, 0, 0);

    for (waited = 0; waited < XHCI_COMMAND_TIMEOUT_US; waited += 10U) {
        const volatile xhci_trb_t *event = &xhci_event_ring[index];
        ULONG control, status;
        UQUAD address;

        invalidate_data_cache(&xhci_event_ring[index], sizeof(*event));
        control = le2cpu32(event->control);
        if (!(control & XHCI_TRB_CYCLE)) {
            udelay(10);
            continue;
        }
        data_mem_barrier();
        address = ((UQUAD)le2cpu32(event->param_hi) << 32) | le2cpu32(event->param_lo);
        status = le2cpu32(event->status);
        index++;
        xhci_writeq(priv->rt_base, XHCI_RT_IR0_ERDP,
                    (priv->event_dma + index * sizeof(*event)) | XHCI_ERDP_BUSY);
        if (((control >> XHCI_TRB_TYPE_SHIFT) & 0x3fU) == XHCI_TRB_TYPE_CMD_EVENT)
            return address == priv->cmd_dma && XHCI_TRB_COMPLETION(status) == XHCI_COMPLETION_SUCCESS;
        if (index == XHCI_TRBS_PER_SEGMENT - 1U)
            break;
    }
    return FALSE;
}

static long xhci_lowlevel_init(struct xhci_priv *priv)
{
    UWORD command;
    long result = EOPNOTSUPP;

    if (!xhci_platform_probe(&priv->platform)) {
        KINFO(("xhci: PCI controller resources unavailable\n"));
        return EOPNOTSUPP;
    }
    command = priv->platform.pci_command;
    if (!xhci_get_layout(priv) || !xhci_take_ownership(priv) ||
        !xhci_hw_reset(priv))
        goto restore_pci;

    xhci_configure_slots(priv);
    xhci_init_dcbaa();
    if (!xhci_dma(priv, xhci_dcbaa, sizeof(xhci_dcbaa), 64, &priv->dcbaa_dma) ||
        !xhci_dma(priv, xhci_cmd_ring, sizeof(xhci_cmd_ring), 64, &priv->cmd_dma) ||
        !xhci_dma(priv, xhci_event_ring, sizeof(xhci_event_ring), 64, &priv->event_dma) ||
        !xhci_dma(priv, &xhci_erst, sizeof(xhci_erst), 64, &priv->erst_dma) ||
        !xhci_init_scratchpad(priv)) {
        KINFO(("xhci: controller DMA requirements cannot be met\n"));
        goto restore_pci;
    }

    xhci_init_command_ring(priv);
    xhci_writeq(priv->op_base, XHCI_OP_DCBAAP, priv->dcbaa_dma);
    xhci_init_event_ring(priv);
    xhci_writel(priv->op_base, XHCI_OP_DNCTRL, 0);

    if (pci_write_config_word(priv->platform.pci, PCI_CONFIG_COMMAND,
                              command | PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER) != PCI_SUCCESSFUL)
        goto restore_pci;
    if (!xhci_hw_start(priv) || !xhci_command_probe(priv)) {
        KINFO(("xhci: command/event ring probe failed\n"));
        result = ETIMEDOUT;
    } else {
        xhci_trace_ports(priv);
        KINFO(("xhci: command/event ring probe passed\n"));
    }

    /* Until transfer servicing exists, leave no active DMA on return. */
    if (!xhci_hw_reset(priv)) {
        command &= ~PCI_COMMAND_BUS_MASTER;
        result = ETIMEDOUT;
    }

restore_pci:
    pci_write_config_word(priv->platform.pci, PCI_CONFIG_COMMAND, command);
    return result;
}

static long xhci_ioctl(struct ucdif *u, short cmd, long arg)
{
    struct xhci_priv *priv;

    priv = (struct xhci_priv *)u->ucd_priv;

    switch (cmd) {
    case LOWLEVEL_INIT:
        return xhci_lowlevel_init(priv);
    case LOWLEVEL_STOP:
        return E_OK;
    case SUBMIT_CONTROL_MSG:
    case SUBMIT_BULK_MSG:
    case SUBMIT_INT_MSG:
        (void)arg;
        KINFO(("xhci: transfer submission is not implemented yet\n"));
        return EOPNOTSUPP;
    default:
        (void)arg;
        return EINVFN;
    }
}

void xhci_init(void)
{
    KDEBUG(("xhci_init\n"));
    if (ucd_register(&xhci_uif, &root_hub_dev)) {
        KINFO(("xhci_init(): ucd register failed!\n"));
        return;
    }

    KDEBUG(("xhci_init(): ucd register succeeded!\n"));
}
