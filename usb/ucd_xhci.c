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
#include "intmath.h"
#include "kowner.h"
#include "xhci_platform.h"
#include "endian.h"
#include "biosext.h"
#include "ucd_xhci.h"
#include "xhci_hw.h"
#include "xhci_root.h"

typedef char xhci_trb_size_check[(sizeof(xhci_trb_t) == 16U) ? 1 : -1];
typedef char xhci_qword_size_check[(sizeof(xhci_qword_t) == 8U) ? 1 : -1];
typedef char xhci_erst_entry_size_check[(sizeof(xhci_erst_entry_t) == 16U) ? 1 : -1];

#define XHCI_CONTEXT_MAX 64U
#define XHCI_CONTROL_DCI 1U
#define XHCI_EVENT_RESIDUAL 0xffffffUL
#define XHCI_SPEED_FULL 1U
#define XHCI_SPEED_LOW  2U
#define XHCI_SPEED_HIGH 3U
#define XHCI_EP0_MPS_HIGH 64U
#define XHCI_EP0_MPS_INITIAL 8U
#define XHCI_ENDPOINTS_PER_SLOT 4U
#define XHCI_ENDPOINT_BUF_SIZE 4096U
#define XHCI_BULK_TIMEOUT_US 5000000UL
#define XHCI_EVENT_BUDGET 16U

struct xhci_ring {
    xhci_trb_t *trbs;
    UQUAD dma;
    unsigned index;
    ULONG cycle;
};

struct xhci_endpoint {
    struct xhci_ring ring;
    struct usb_async_int_msg *async;
    UQUAD buffer_dma;
    UQUAD pending_trb;
    unsigned dci;
    BOOL reported;
};

struct xhci_slot {
    struct usb_device *device;
    struct xhci_ring ep0;
    unsigned packet_size;
    BOOL packet_known;
    unsigned context_entries;
    struct xhci_endpoint endpoints[XHCI_ENDPOINTS_PER_SLOT];
};

struct xhci_event {
    UQUAD address;
    ULONG status;
    ULONG control;
};

struct xhci_priv {
    xhci_platform_t platform;
    BOOL ac64;
    struct xhci_ring cmd;
    unsigned event_index;
    ULONG event_cycle;
    unsigned context_bytes;
    struct xhci_slot slots[XHCI_MAX_SLOTS_ENABLED];
    BOOL running;
    BOOL busy;
    BOOL configured;
    BOOL have_irq;
    BOOL irq_live;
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
static void xhci_dispatch_async(struct xhci_priv *priv, const struct xhci_event *event);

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
    UCD_ADDRESS_FIRST,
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
        !xhci_in_bar(priv, dboff, 4U * (min(priv->max_slots, XHCI_MAX_SLOTS_ENABLED) + 1U)))
        return FALSE;

    priv->op_base = priv->cap_base + caplength;
    priv->rt_base = priv->cap_base + rtsoff;
    priv->doorbell = priv->cap_base + dboff;
    hcc = xhci_readl(priv->cap_base, XHCI_CAP_HCCPARAMS1);
    priv->ac64 = (hcc & XHCI_HCC_AC64) != 0;
    priv->context_bytes = (hcc & XHCI_HCC_CSZ) ? 64 : 32;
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

static ULONG xhci_input_context[33U * XHCI_CONTEXT_MAX / sizeof(ULONG)] __aligned(XHCI_DMA_ALIGN);
static ULONG xhci_device_context[XHCI_MAX_SLOTS_ENABLED][32U * XHCI_CONTEXT_MAX / sizeof(ULONG)]
    __aligned(XHCI_DMA_ALIGN);
static xhci_trb_t xhci_ep0_ring[XHCI_MAX_SLOTS_ENABLED][XHCI_TRBS_PER_SEGMENT]
    __aligned(XHCI_DMA_ALIGN);
static UBYTE xhci_control_buffer[USB_BUFSIZ] __aligned(XHCI_DMA_ALIGN);

static xhci_trb_t xhci_endpoint_rings[XHCI_MAX_SLOTS_ENABLED][XHCI_ENDPOINTS_PER_SLOT][XHCI_TRBS_PER_SEGMENT]
    __aligned(XHCI_DMA_ALIGN);
static UBYTE xhci_endpoint_buffers[XHCI_MAX_SLOTS_ENABLED][XHCI_ENDPOINTS_PER_SLOT][XHCI_ENDPOINT_BUF_SIZE]
    __aligned(XHCI_ENDPOINT_BUF_SIZE);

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
static void xhci_ring_init(struct xhci_ring *ring, xhci_trb_t *trbs, UQUAD dma)
{
    xhci_trb_t *link = &trbs[XHCI_TRBS_PER_SEGMENT - 1U];

    ring->trbs = trbs;
    ring->dma = dma;
    ring->index = 0;
    ring->cycle = XHCI_TRB_CYCLE;
    memset(trbs, 0, sizeof(*trbs) * XHCI_TRBS_PER_SEGMENT);
    link->param_lo = cpu2le32((ULONG)dma);
    link->param_hi = cpu2le32((ULONG)(dma >> 32));
    link->control = cpu2le32(XHCI_TRB_TYPE(XHCI_TRB_TYPE_LINK) | XHCI_TRB_LINK_TOGGLE);
    flush_data_cache(trbs, sizeof(*trbs) * XHCI_TRBS_PER_SEGMENT);
}

static UQUAD xhci_enqueue(struct xhci_ring *ring, UQUAD param, ULONG status, ULONG control)
{
    unsigned index = ring->index;
    xhci_trb_t *trb = &ring->trbs[index];

    trb->param_lo = cpu2le32((ULONG)param);
    trb->param_hi = cpu2le32((ULONG)(param >> 32));
    trb->status = cpu2le32(status);
    data_mem_barrier();
    trb->control = cpu2le32(control | ring->cycle);
    flush_data_cache(trb, sizeof(*trb));

    if (++ring->index == XHCI_TRBS_PER_SEGMENT - 1U) {
        ULONG link = XHCI_TRB_TYPE(XHCI_TRB_TYPE_LINK) | XHCI_TRB_LINK_TOGGLE;
        trb++;
        trb->control = cpu2le32(link | ring->cycle);
        flush_data_cache(trb, sizeof(*trb));
        ring->index = 0;
        ring->cycle ^= XHCI_TRB_CYCLE;
    }
    return ring->dma + index * sizeof(*trb);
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
    priv->event_index = 0;
    priv->event_cycle = XHCI_TRB_CYCLE;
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

static BOOL xhci_read_event(struct xhci_priv *priv, struct xhci_event *out)
{
    xhci_trb_t *entry = &xhci_event_ring[priv->event_index];
    const volatile xhci_trb_t *event = entry;
    ULONG control;

    invalidate_data_cache(entry, sizeof(*entry));
    control = le2cpu32(event->control);
    if ((control & XHCI_TRB_CYCLE) != priv->event_cycle)
        return FALSE;
    data_mem_barrier();
    out->address = ((UQUAD)le2cpu32(event->param_hi) << 32) | le2cpu32(event->param_lo);
    out->status = le2cpu32(event->status);
    out->control = control;
    if (++priv->event_index == XHCI_TRBS_PER_SEGMENT) {
        priv->event_index = 0;
        priv->event_cycle ^= XHCI_TRB_CYCLE;
    }
    xhci_writeq(priv->rt_base, XHCI_RT_IR0_ERDP,
                (priv->event_dma + priv->event_index * sizeof(*entry)) | XHCI_ERDP_BUSY);
    return TRUE;
}

static unsigned xhci_event_type(const struct xhci_event *event)
{
    return (event->control >> XHCI_TRB_TYPE_SHIFT) & 0x3fU;
}

static void xhci_dma_timeout(struct xhci_priv *priv)
{
    UWORD command;

    priv->running = FALSE;
    xhci_writel(priv->rt_base, XHCI_RT_IR0_IMAN, 0);
    if (pci_read_config_word(priv->platform.pci, PCI_CONFIG_COMMAND, &command) == PCI_SUCCESSFUL)
        pci_write_config_word(priv->platform.pci, PCI_CONFIG_COMMAND, command & ~PCI_COMMAND_BUS_MASTER);
}

static BOOL xhci_command(struct xhci_priv *priv, UQUAD param, ULONG control, unsigned *slot)
{
    ULONG waited;
    UQUAD expected = xhci_enqueue(&priv->cmd, param, 0, control);

    xhci_writel(priv->doorbell, 0, 0);
    for (waited = 0; waited < XHCI_COMMAND_TIMEOUT_US; waited += 10U) {
        struct xhci_event event;

        if (xhci_read_event(priv, &event)) {
            if (xhci_event_type(&event) == XHCI_TRB_TYPE_CMD_EVENT && event.address == expected) {
                if (slot)
                    *slot = event.control >> XHCI_TRB_SLOT_SHIFT;
                return XHCI_TRB_COMPLETION(event.status) == XHCI_COMPLETION_SUCCESS;
            }
            xhci_dispatch_async(priv, &event);
        }
        udelay(10);
    }

    /* A timed out command may still complete. Do not reuse the ring. */
    xhci_dma_timeout(priv);
    return FALSE;
}

static ULONG *xhci_input(struct xhci_priv *priv, unsigned context)
{
    return xhci_input_context + context * priv->context_bytes / sizeof(ULONG);
}

static void xhci_ep0_context(struct xhci_priv *priv, struct xhci_slot *slot, unsigned packet_size)
{
    ULONG *ep = xhci_input(priv, 2);

    ep[1] = cpu2le32((packet_size << 16) | (4U << 3) | (3U << 1));
    ep[2] = cpu2le32((ULONG)slot->ep0.dma | XHCI_TRB_CYCLE);
    ep[3] = cpu2le32((ULONG)(slot->ep0.dma >> 32));
    ep[4] = cpu2le32(8U);
}

static BOOL xhci_address(struct xhci_priv *priv, struct usb_device *dev)
{
    unsigned slot_id = 0;
    unsigned index;
    ULONG port, speed;
    UQUAD output_dma, ring_dma, input_dma;
    struct xhci_slot *slot;
    ULONG *context;
    ULONG slot_field;

    if (dev->parent != root_hub_dev || dev->portnr < 1 || dev->portnr > priv->max_ports)
        return FALSE;
    port = xhci_readl(priv->op_base, XHCI_OP_PORTSC(dev->portnr - 1));
    speed = (port & XHCI_PORTSC_SPEED_MASK) >> XHCI_PORTSC_SPEED_SHIFT;
    if (!(port & XHCI_PORTSC_PED) || speed < XHCI_SPEED_FULL || speed > XHCI_SPEED_HIGH ||
        !xhci_command(priv, 0, XHCI_TRB_TYPE(XHCI_TRB_ENABLE_SLOT), &slot_id) ||
        !slot_id || slot_id > priv->slots_enabled)
        return FALSE;

    index = slot_id - 1;
    slot_field = slot_id << XHCI_TRB_SLOT_SHIFT;
    slot = &priv->slots[index];
    if (!xhci_dma(priv, xhci_device_context[index], sizeof(xhci_device_context[index]), 64, &output_dma) ||
        !xhci_dma(priv, xhci_ep0_ring[index], sizeof(xhci_ep0_ring[index]), 64, &ring_dma) ||
        !xhci_dma(priv, xhci_input_context, sizeof(xhci_input_context), 64, &input_dma))
        goto disable;

    memset(xhci_device_context[index], 0, sizeof(xhci_device_context[index]));
    flush_data_cache(xhci_device_context[index], sizeof(xhci_device_context[index]));
    xhci_store_address(&xhci_dcbaa[slot_id], output_dma);
    flush_data_cache(xhci_dcbaa, sizeof(xhci_dcbaa));
    xhci_ring_init(&slot->ep0, xhci_ep0_ring[index], ring_dma);

    memset(xhci_input_context, 0, sizeof(xhci_input_context));
    xhci_input_context[1] = cpu2le32(3U);
    context = xhci_input(priv, 1);
    context[0] = cpu2le32((speed << 20) | (1UL << 27));
    context[1] = cpu2le32((ULONG)dev->portnr << 16);
    slot->packet_size = speed == XHCI_SPEED_HIGH ? XHCI_EP0_MPS_HIGH : XHCI_EP0_MPS_INITIAL;
    slot->packet_known = speed != XHCI_SPEED_FULL;
    xhci_ep0_context(priv, slot, slot->packet_size);
    flush_data_cache(xhci_input_context, sizeof(xhci_input_context));
    if (!xhci_command(priv, input_dma, XHCI_TRB_TYPE(XHCI_TRB_ADDRESS_DEVICE) | slot_field, NULL))
        goto disable;
    slot->device = dev;
    slot->context_entries = 1;
    return TRUE;

disable:
    if (priv->running &&
        xhci_command(priv, 0, XHCI_TRB_TYPE(XHCI_TRB_DISABLE_SLOT) | slot_field, NULL)) {
        xhci_store_address(&xhci_dcbaa[slot_id], 0);
        flush_data_cache(xhci_dcbaa, sizeof(xhci_dcbaa));
    }
    return FALSE;
}

static BOOL xhci_recover_stall(struct xhci_priv *priv, unsigned id,
                               unsigned dci, const struct xhci_ring *ring)
{
    ULONG target = (id << XHCI_TRB_SLOT_SHIFT) | (dci << XHCI_TRB_ENDPOINT_SHIFT);
    UQUAD dequeue = ring->dma + ring->index * sizeof(*ring->trbs);

    return xhci_command(priv, 0, target | XHCI_TRB_TYPE(XHCI_TRB_RESET_EP), NULL) &&
           xhci_command(priv, dequeue | ring->cycle, target | XHCI_TRB_TYPE(XHCI_TRB_SET_DEQUEUE), NULL);
}

static BOOL xhci_update_ep0(struct xhci_priv *priv, unsigned index, unsigned packet)
{
    struct xhci_slot *slot = &priv->slots[index];
    UQUAD input_dma;

    if (!packet || packet == slot->packet_size)
        return TRUE;
    if ((packet != 8 && packet != 16 && packet != 32 && packet != 64) ||
        !xhci_dma(priv, xhci_input_context, sizeof(xhci_input_context), 64, &input_dma))
        return FALSE;
    memset(xhci_input_context, 0, sizeof(xhci_input_context));
    xhci_input_context[1] = cpu2le32(1U << XHCI_CONTROL_DCI);
    xhci_input(priv, 2)[1] = cpu2le32(packet << 16);
    flush_data_cache(xhci_input_context, sizeof(xhci_input_context));
    if (!xhci_command(priv, input_dma, XHCI_TRB_TYPE(XHCI_TRB_EVALUATE_CTX) |
                      ((index + 1U) << XHCI_TRB_SLOT_SHIFT), NULL))
        return FALSE;
    slot->packet_size = packet;
    return TRUE;
}

static BOOL xhci_wait_control(struct xhci_priv *priv, unsigned slot, UQUAD status_trb,
                              UQUAD data_trb, UWORD size, unsigned *actual)
{
    ULONG waited;

    *actual = size;
    for (waited = 0; waited < XHCI_COMMAND_TIMEOUT_US; waited += 10U) {
        struct xhci_event event;

        if (!xhci_read_event(priv, &event)) {
            udelay(10);
            continue;
        }
        if (xhci_event_type(&event) == XHCI_TRB_TRANSFER_EVENT &&
            (event.control >> XHCI_TRB_SLOT_SHIFT) == slot &&
            ((event.control >> XHCI_TRB_ENDPOINT_SHIFT) & 0x1fU) == XHCI_CONTROL_DCI) {
            unsigned code = XHCI_TRB_COMPLETION(event.status);

            if (event.address == status_trb && code == XHCI_COMPLETION_SUCCESS)
                return TRUE;
            if (data_trb && event.address == data_trb && code == XHCI_COMPLETION_SHORT) {
                ULONG remaining = event.status & XHCI_EVENT_RESIDUAL;

                if (remaining > size)
                    return FALSE;
                *actual = size - remaining;
                continue;
            }
            if (code == XHCI_COMPLETION_STALL)
                xhci_recover_stall(priv, slot, XHCI_CONTROL_DCI, &priv->slots[slot - 1U].ep0);
            return FALSE;
        }
        xhci_dispatch_async(priv, &event);
    }

    /* A timed out transfer may still own the shared bounce buffer. */
    xhci_dma_timeout(priv);
    return FALSE;
}

static long xhci_control(struct xhci_priv *priv, struct control_msg *msg)
{
    struct usb_device *dev = msg->dev;
    const struct devrequest *setup = msg->setup;
    BOOL in = (setup->requesttype & USB_DIR_IN) != 0;
    UQUAD buffer_dma, data_trb = 0, status_trb;
    ULONG setup_words[2];
    struct devrequest request;
    ULONG setup_type;
    unsigned index, actual, size = msg->size;
    BOOL initial_descriptor;
    struct xhci_ring *ring;

    if (priv->running && dev == root_hub_dev)
        return xhci_root_control(priv->op_base, min(priv->max_ports, USB_MAXCHILDREN), msg);

    dev->act_len = 0;
    dev->status = USB_ST_STALLED;
    if (!priv->running)
        return EGENRL;
    if (setup->requesttype == USB_RECIP_DEVICE && setup->request == USB_REQ_SET_ADDRESS) {
        if (!xhci_address(priv, dev))
            return EGENRL;
        dev->status = 0;
        return E_OK;
    }

    for (index = 0; index < priv->slots_enabled; index++)
        if (priv->slots[index].device == dev)
            break;
    if (index == priv->slots_enabled || size > sizeof(xhci_control_buffer))
        return EGENRL;

    initial_descriptor = !priv->slots[index].packet_known && in &&
        setup->request == USB_REQ_GET_DESCRIPTOR && (le2cpu16(setup->value) >> 8) == USB_DT_DEVICE;
    request = *setup;
    if (initial_descriptor && size > 8) {
        size = 8;
        request.length = cpu2le16(size);
    }

    ring = &priv->slots[index].ep0;
    if (size) {
        if (!xhci_dma(priv, xhci_control_buffer, sizeof(xhci_control_buffer), XHCI_DMA_ALIGN, &buffer_dma))
            return EGENRL;
        if (!in)
            memcpy(xhci_control_buffer, msg->data, size);
        flush_data_cache(xhci_control_buffer, sizeof(xhci_control_buffer));
    }

    memcpy(setup_words, &request, sizeof(setup_words));
    setup_type = size ? ((in ? 3U : 2U) << 16) : 0U;
    xhci_enqueue(ring, ((UQUAD)le2cpu32(setup_words[1]) << 32) | le2cpu32(setup_words[0]),
                 sizeof(setup_words), XHCI_TRB_TYPE(XHCI_TRB_SETUP) | XHCI_TRB_IDT | setup_type);
    if (size)
        data_trb = xhci_enqueue(ring, buffer_dma, size, XHCI_TRB_TYPE(XHCI_TRB_DATA) |
                                (in ? XHCI_TRB_DIRECTION_IN | XHCI_TRB_ISP : 0));
    status_trb = xhci_enqueue(ring, 0, 0, XHCI_TRB_TYPE(XHCI_TRB_STATUS) | XHCI_TRB_IOC |
                              ((!size || !in) ? XHCI_TRB_DIRECTION_IN : 0));
    xhci_writel(priv->doorbell, 4U * (index + 1U), XHCI_CONTROL_DCI);
    if (!xhci_wait_control(priv, index + 1U, status_trb, data_trb, size, &actual))
        return EGENRL;
    if (in && actual) {
        invalidate_data_cache(xhci_control_buffer, actual);
        memcpy(msg->data, xhci_control_buffer, actual);
    }
    if (initial_descriptor) {
        if (actual < 8 || !xhci_update_ep0(priv, index, xhci_control_buffer[7]))
            return EGENRL;
        priv->slots[index].packet_known = TRUE;
    }
    dev->act_len = actual;
    dev->status = 0;
    return E_OK;
}

static unsigned xhci_find_slot(const struct xhci_priv *priv, const struct usb_device *dev)
{
    unsigned slot;

    for (slot = 0; slot < priv->slots_enabled; slot++)
        if (priv->slots[slot].device == dev)
            return slot;
    return XHCI_MAX_SLOTS_ENABLED;
}

static void xhci_release_device(struct xhci_priv *priv, const struct usb_device *dev)
{
    unsigned index = xhci_find_slot(priv, dev);
    unsigned id = index + 1U;

    if (!priv->running || index == XHCI_MAX_SLOTS_ENABLED)
        return;

    if (xhci_command(priv, 0, XHCI_TRB_TYPE(XHCI_TRB_DISABLE_SLOT) |
                     (id << XHCI_TRB_SLOT_SHIFT), NULL)) {
        xhci_store_address(&xhci_dcbaa[id], 0);
        flush_data_cache(xhci_dcbaa, sizeof(xhci_dcbaa));
        memset(&priv->slots[index], 0, sizeof(priv->slots[index]));
    }
}

static unsigned xhci_interrupt_interval(long speed, long usb_interval)
{
    unsigned interval;

    if (speed == USB_SPEED_HIGH)
        return min(usb_interval, 16L) - 1U;
    interval = 3;
    while ((1UL << (interval + 1U)) <= (ULONG)usb_interval * 8U && interval < 10)
        interval++;
    return interval;
}

static BOOL xhci_configure_endpoint(struct xhci_priv *priv, unsigned index, unsigned ep_index,
                                    unsigned dci, unsigned type, unsigned packet, unsigned interval)
{
    struct xhci_slot *slot = &priv->slots[index];
    struct xhci_endpoint *endpoint = &slot->endpoints[ep_index];
    unsigned entries = max(slot->context_entries, dci);
    xhci_trb_t *trbs = xhci_endpoint_rings[index][ep_index];
    ULONG *input_ep, *input_slot;
    UQUAD ring_dma, input_dma;

    if (!packet ||
        !xhci_dma(priv, trbs, sizeof(xhci_endpoint_rings[index][ep_index]), 64, &ring_dma) ||
        !xhci_dma(priv, xhci_input_context, sizeof(xhci_input_context), 64, &input_dma) ||
        !xhci_dma(priv, xhci_endpoint_buffers[index][ep_index], XHCI_ENDPOINT_BUF_SIZE,
                  XHCI_ENDPOINT_BUF_SIZE, &endpoint->buffer_dma))
        return FALSE;

    xhci_ring_init(&endpoint->ring, trbs, ring_dma);
    invalidate_data_cache(xhci_device_context[index], sizeof(xhci_device_context[index]));
    memset(xhci_input_context, 0, sizeof(xhci_input_context));
    xhci_input_context[1] = cpu2le32(1UL | (1UL << dci));
    input_slot = xhci_input(priv, 1);
    memcpy(input_slot, xhci_device_context[index], priv->context_bytes);
    input_slot[0] = cpu2le32((le2cpu32(input_slot[0]) & 0x07ffffffUL) | (entries << 27));
    input_ep = xhci_input(priv, dci + 1U);
    input_ep[0] = cpu2le32(interval << 16);
    input_ep[1] = cpu2le32((packet << 16) | (type << 3) | (3U << 1));
    input_ep[2] = cpu2le32((ULONG)ring_dma | XHCI_TRB_CYCLE);
    input_ep[3] = cpu2le32((ULONG)(ring_dma >> 32));
    input_ep[4] = cpu2le32((type == 7 ? packet << 16 : 0U) | packet);
    flush_data_cache(xhci_input_context, sizeof(xhci_input_context));

    if (!xhci_command(priv, input_dma, XHCI_TRB_TYPE(XHCI_TRB_CONFIGURE_EP) |
                      ((index + 1U) << XHCI_TRB_SLOT_SHIFT), NULL))
        return FALSE;
    slot->context_entries = entries;
    endpoint->dci = dci;
    return TRUE;
}

static void xhci_queue_interrupt(struct xhci_priv *priv, unsigned index, unsigned ep_index)
{
    struct xhci_endpoint *endpoint = &priv->slots[index].endpoints[ep_index];
    UBYTE *buffer = xhci_endpoint_buffers[index][ep_index];

    invalidate_data_cache(buffer, XHCI_ENDPOINT_BUF_SIZE);
    endpoint->pending_trb = xhci_enqueue(&endpoint->ring, endpoint->buffer_dma, endpoint->async->transfer_len,
                                         XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC | XHCI_TRB_ISP);
    xhci_writel(priv->doorbell, 4U * (index + 1U), endpoint->dci);
}

static unsigned xhci_find_endpoint(struct xhci_slot *slot, unsigned dci, unsigned *available)
{
    unsigned index;

    *available = XHCI_ENDPOINTS_PER_SLOT;
    for (index = 0; index < XHCI_ENDPOINTS_PER_SLOT; index++) {
        if (slot->endpoints[index].dci == dci)
            break;
        if (!slot->endpoints[index].dci && *available == XHCI_ENDPOINTS_PER_SLOT)
            *available = index;
    }
    return index;
}

static long xhci_interrupt(struct xhci_priv *priv, struct usb_async_int_msg *msg, BOOL submit)
{
    unsigned index = xhci_find_slot(priv, msg->dev);
    unsigned number = usb_pipeendpoint(msg->pipe);
    unsigned dci = 2U * number + 1U;
    unsigned packet = usb_maxpacket(msg->dev, msg->pipe) & 0x7ffU;
    struct xhci_slot *slot;
    struct xhci_endpoint *endpoint;
    unsigned ep_index, free_ep;

    if (!priv->running || index == XHCI_MAX_SLOTS_ENABLED || !number || number > 15 ||
        !usb_pipeint(msg->pipe) || !usb_pipein(msg->pipe) ||
        msg->interval < 1 || msg->interval > 255 ||
        msg->transfer_len < 1 || msg->transfer_len > packet)
        return EINVFN;

    slot = &priv->slots[index];
    ep_index = xhci_find_endpoint(slot, dci, &free_ep);
    if (!submit) {
        if (ep_index < XHCI_ENDPOINTS_PER_SLOT && slot->endpoints[ep_index].async == msg)
            slot->endpoints[ep_index].async = NULL;
        return E_OK;
    }
    if (ep_index == XHCI_ENDPOINTS_PER_SLOT) {
        unsigned interval = xhci_interrupt_interval(msg->dev->speed, msg->interval);

        ep_index = free_ep;
        if (ep_index == XHCI_ENDPOINTS_PER_SLOT ||
            !xhci_configure_endpoint(priv, index, ep_index, dci, 7U, packet, interval))
            return EGENRL;
    }
    endpoint = &slot->endpoints[ep_index];
    if (endpoint->async || endpoint->pending_trb)
        return EGENRL;

    endpoint->async = msg;
    endpoint->reported = FALSE;
    xhci_queue_interrupt(priv, index, ep_index);
    return E_OK;
}

static BOOL xhci_wait_bulk(struct xhci_priv *priv, unsigned id, struct xhci_endpoint *ep,
                           UQUAD expected, ULONG timeout, ULONG *remaining)
{
    ULONG waited;

    for (waited = 0; waited < timeout; waited += 50U) {
        struct xhci_event event;

        if (!xhci_read_event(priv, &event)) {
            udelay(50);
            continue;
        }
        if (xhci_event_type(&event) == XHCI_TRB_TRANSFER_EVENT && event.address == expected &&
            (event.control >> XHCI_TRB_SLOT_SHIFT) == id &&
            ((event.control >> XHCI_TRB_ENDPOINT_SHIFT) & 0x1fU) == ep->dci) {
            unsigned code = XHCI_TRB_COMPLETION(event.status);

            *remaining = event.status & XHCI_EVENT_RESIDUAL;
            if (code == XHCI_COMPLETION_STALL)
                xhci_recover_stall(priv, id, ep->dci, &ep->ring);
            return code == XHCI_COMPLETION_SUCCESS || code == XHCI_COMPLETION_SHORT;
        }
        xhci_dispatch_async(priv, &event);
    }
    xhci_dma_timeout(priv);
    return FALSE;
}

static long xhci_bulk(struct xhci_priv *priv, struct bulk_msg *msg)
{
    struct usb_device *dev = msg->dev;
    unsigned index = xhci_find_slot(priv, dev);
    unsigned number = usb_pipeendpoint(msg->pipe);
    BOOL in = usb_pipein(msg->pipe);
    unsigned dci = 2U * number + in;
    unsigned packet = usb_maxpacket(dev, msg->pipe) & 0x7ffU;
    unsigned ep_index, free_ep;
    struct xhci_endpoint *endpoint;
    UBYTE *buffer;

    dev->act_len = 0;
    dev->status = USB_ST_STALLED;
    if (!priv->running || index == XHCI_MAX_SLOTS_ENABLED || !usb_pipebulk(msg->pipe) ||
        !number || number > 15 || !packet || msg->len < 0 || (msg->len && !msg->data))
        return EINVFN;

    ep_index = xhci_find_endpoint(&priv->slots[index], dci, &free_ep);
    if (ep_index == XHCI_ENDPOINTS_PER_SLOT) {
        ep_index = free_ep;
        if (ep_index == XHCI_ENDPOINTS_PER_SLOT ||
            !xhci_configure_endpoint(priv, index, ep_index, dci, in ? 6U : 2U, packet, 0))
            return EGENRL;
    }
    endpoint = &priv->slots[index].endpoints[ep_index];
    buffer = xhci_endpoint_buffers[index][ep_index];
    do {
        UBYTE *data = (UBYTE *)msg->data;
        long outstanding = msg->len - dev->act_len;
        ULONG length = outstanding > XHCI_ENDPOINT_BUF_SIZE
            ? (XHCI_ENDPOINT_BUF_SIZE / packet) * packet : outstanding;
        ULONG remaining;
        UQUAD trb;

        if (data)
            data += dev->act_len;
        if (!in && length)
            memcpy(buffer, data, length);
        flush_data_cache(buffer, XHCI_ENDPOINT_BUF_SIZE);
        trb = xhci_enqueue(&endpoint->ring, endpoint->buffer_dma, length,
                           XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC | XHCI_TRB_ISP);
        xhci_writel(priv->doorbell, 4U * (index + 1U), dci);
        if (!xhci_wait_bulk(priv, index + 1U, endpoint, trb, XHCI_BULK_TIMEOUT_US, &remaining) ||
            remaining > length)
            return EGENRL;
        if (in && length != remaining) {
            invalidate_data_cache(buffer, XHCI_ENDPOINT_BUF_SIZE);
            memcpy(data, buffer, length - remaining);
        }
        dev->act_len += length - remaining;
        if (remaining)
            break;
    } while (dev->act_len < msg->len);

    dev->status = 0;
    return E_OK;
}

static void xhci_dispatch_async(struct xhci_priv *priv, const struct xhci_event *event)
{
    unsigned id = event->control >> XHCI_TRB_SLOT_SHIFT;
    unsigned dci = (event->control >> XHCI_TRB_ENDPOINT_SHIFT) & 0x1fU;
    unsigned ep_index;
    struct xhci_slot *slot;

    if (xhci_event_type(event) != XHCI_TRB_TRANSFER_EVENT || !id || id > priv->slots_enabled ||
        dci == XHCI_CONTROL_DCI)
        return;

    slot = &priv->slots[id - 1U];
    for (ep_index = 0; ep_index < XHCI_ENDPOINTS_PER_SLOT; ep_index++) {
        struct xhci_endpoint *endpoint = &slot->endpoints[ep_index];
        struct usb_async_int_msg *msg = endpoint->async;
        ULONG remaining;
        unsigned code;

        if (endpoint->dci != dci || endpoint->pending_trb != event->address)
            continue;
        endpoint->pending_trb = 0;
        if (!msg)
            return;
        code = XHCI_TRB_COMPLETION(event->status);
        remaining = event->status & XHCI_EVENT_RESIDUAL;
        if ((code == XHCI_COMPLETION_SUCCESS || code == XHCI_COMPLETION_SHORT) &&
            remaining <= (ULONG)msg->transfer_len) {
            LONG actual = msg->transfer_len - remaining;
            UBYTE *buffer = xhci_endpoint_buffers[id - 1U][ep_index];

            invalidate_data_cache(buffer, XHCI_ENDPOINT_BUF_SIZE);
            memcpy(msg->buffer, buffer, actual);
            if (!endpoint->reported) {
                KDEBUG(("xhci: first interrupt report from slot %u endpoint %u\n", id, dci));
                endpoint->reported = TRUE;
            }
            msg->callback(msg, 0, actual);
            if (endpoint->async == msg)
                xhci_queue_interrupt(priv, id - 1U, ep_index);
        } else {
            endpoint->async = NULL;
            msg->callback(msg, USB_ST_CRC_ERR, 0);
        }
        return;
    }
}

static void xhci_service(struct xhci_priv *priv)
{
    struct xhci_event event;
    unsigned budget = XHCI_EVENT_BUDGET;

    if (!priv->running || priv->busy)
        return;
    while (budget-- && xhci_read_event(priv, &event))
        xhci_dispatch_async(priv, &event);
}

static void xhci_irq(void *arg)
{
    struct xhci_priv *priv = arg;

    if (!(xhci_readl(priv->rt_base, XHCI_RT_IR0_IMAN) & XHCI_IMAN_PENDING))
        return;

    xhci_writel(priv->op_base, XHCI_OP_USBSTS, XHCI_STS_EINT);
    xhci_writel(priv->rt_base, XHCI_RT_IR0_IMAN, XHCI_IMAN_ENABLE | XHCI_IMAN_PENDING);
    xhci_service(priv);
    /* A pending interrupt can outlive events already consumed by a
     * synchronous transfer. Release EHB even when no event was read. */
    xhci_writeq(priv->rt_base, XHCI_RT_IR0_ERDP,
                (priv->event_dma + priv->event_index * sizeof(xhci_trb_t)) | XHCI_ERDP_BUSY);
}

void xhci_poll(void)
{
    struct xhci_priv *priv = &xhci_local;

    if (!priv->running || priv->busy)
        return;

    if (!priv->have_irq) {
        /* Use the 200 Hz timer when the platform has no PCI IRQ route. */
        xhci_service(priv);
    } else if (!priv->irq_live) {
        ULONG command = xhci_readl(priv->op_base, XHCI_OP_USBCMD);
        UWORD pci_command;

        /* The first timer tick establishes that the platform's interrupt
         * controller is initialized. Leave INTx deasserted until then. */
        xhci_service(priv);
        if (pci_read_config_word(priv->platform.pci, PCI_CONFIG_COMMAND, &pci_command) == PCI_SUCCESSFUL)
            pci_write_config_word(priv->platform.pci, PCI_CONFIG_COMMAND,
                                  pci_command & ~PCI_COMMAND_INTX_DISABLE);
        xhci_writel(priv->op_base, XHCI_OP_USBSTS, XHCI_STS_EINT);
        xhci_writel(priv->rt_base, XHCI_RT_IR0_IMAN, XHCI_IMAN_ENABLE | XHCI_IMAN_PENDING);
        xhci_writel(priv->op_base, XHCI_OP_USBCMD, command | XHCI_CMD_INTE);
        priv->irq_live = TRUE;
        KINFO(("xhci: PCI interrupt completions enabled\n"));
    }
}

static long xhci_lowlevel_init(struct xhci_priv *priv)
{
    UWORD command;
    UQUAD cmd_dma;
    long result = EOPNOTSUPP;

    if (!xhci_platform_probe(&priv->platform)) {
        KINFO(("xhci: PCI controller resources unavailable\n"));
        return EOPNOTSUPP;
    }
    command = priv->platform.pci_command;
    priv->running = FALSE;
    memset(priv->slots, 0, sizeof(priv->slots));
    if (!xhci_get_layout(priv) || !xhci_take_ownership(priv) ||
        !xhci_hw_reset(priv))
        goto restore_pci;

    xhci_configure_slots(priv);
    xhci_init_dcbaa();
    if (!xhci_dma(priv, xhci_dcbaa, sizeof(xhci_dcbaa), 64, &priv->dcbaa_dma) ||
        !xhci_dma(priv, xhci_cmd_ring, sizeof(xhci_cmd_ring), 64, &cmd_dma) ||
        !xhci_dma(priv, xhci_event_ring, sizeof(xhci_event_ring), 64, &priv->event_dma) ||
        !xhci_dma(priv, &xhci_erst, sizeof(xhci_erst), 64, &priv->erst_dma) ||
        !xhci_init_scratchpad(priv)) {
        KINFO(("xhci: controller DMA requirements cannot be met\n"));
        goto restore_pci;
    }

    xhci_ring_init(&priv->cmd, xhci_cmd_ring, cmd_dma);
    xhci_writeq(priv->op_base, XHCI_OP_CRCR, cmd_dma | XHCI_TRB_CYCLE);
    xhci_writeq(priv->op_base, XHCI_OP_DCBAAP, priv->dcbaa_dma);
    xhci_init_event_ring(priv);
    xhci_writel(priv->op_base, XHCI_OP_DNCTRL, 0);

    if (pci_write_config_word(priv->platform.pci, PCI_CONFIG_COMMAND,
                              command | PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER) != PCI_SUCCESSFUL)
        goto restore_pci;
    if (xhci_hw_start(priv)) {
        priv->running = TRUE;
        if (xhci_command(priv, 0, XHCI_TRB_TYPE(XHCI_TRB_TYPE_CMD_NOOP), NULL)) {
            xhci_trace_ports(priv);
            KINFO(("xhci: command/event ring probe passed\n"));
            priv->configured = TRUE;
            return E_OK;
        }
    }

    KINFO(("xhci: command/event ring probe failed\n"));
    priv->running = FALSE;
    result = ETIMEDOUT;
    if (!xhci_hw_reset(priv))
        command &= ~PCI_COMMAND_BUS_MASTER;

restore_pci:
    pci_write_config_word(priv->platform.pci, PCI_CONFIG_COMMAND, command);
    return result;
}

static long xhci_ioctl(struct ucdif *u, short cmd, long arg)
{
    struct xhci_priv *priv = (struct xhci_priv *)u->ucd_priv;
    uintptr_t irq;
    long result;

    if (cmd == LOWLEVEL_INIT)
        return xhci_lowlevel_init(priv);

    irq = kowner_irq_save();
    if (priv->busy) {
        kowner_irq_restore(irq);
        return EGENRL;
    }
    priv->busy = TRUE;
    kowner_irq_restore(irq);

    switch (cmd) {
    case LOWLEVEL_STOP:
        priv->configured = FALSE;
        priv->running = FALSE;
        if (priv->have_irq) {
            xhci_writel(priv->rt_base, XHCI_RT_IR0_IMAN, 0);
            pci_unhook_interrupt(priv->platform.pci);
            priv->have_irq = FALSE;
            priv->irq_live = FALSE;
        }
        if (!xhci_hw_reset(priv)) {
            pci_write_config_word(priv->platform.pci, PCI_CONFIG_COMMAND,
                                  priv->platform.pci_command & ~PCI_COMMAND_BUS_MASTER);
            result = ETIMEDOUT;
            break;
        }
        pci_write_config_word(priv->platform.pci, PCI_CONFIG_COMMAND, priv->platform.pci_command);
        result = E_OK;
        break;
    case SUBMIT_CONTROL_MSG:
        result = xhci_control(priv, (struct control_msg *)(uintptr_t)arg);
        break;
    case SUBMIT_BULK_MSG:
        result = xhci_bulk(priv, (struct bulk_msg *)(uintptr_t)arg);
        break;
    case SUBMIT_ASYNC_INT_MSG:
    case CANCEL_ASYNC_INT_MSG:
        result = xhci_interrupt(priv, (struct usb_async_int_msg *)(uintptr_t)arg,
                                cmd == SUBMIT_ASYNC_INT_MSG);
        break;
    case RELEASE_USB_DEVICE:
        xhci_release_device(priv, (struct usb_device *)(uintptr_t)arg);
        result = E_OK;
        break;
    default:
        result = EOPNOTSUPP;
        break;
    }

    irq = kowner_irq_save();
    priv->busy = FALSE;
    if (priv->have_irq)
        xhci_service(priv);
    kowner_irq_restore(irq);
    return result;
}

void xhci_init(void)
{
    KDEBUG(("xhci_init\n"));
    if (ucd_register(&xhci_uif, &root_hub_dev)) {
        if (xhci_local.configured)
            xhci_ioctl(&xhci_uif, LOWLEVEL_STOP, 0);
        root_hub_dev = NULL;
        KINFO(("xhci_init(): ucd register failed!\n"));
        return;
    }

    xhci_local.have_irq = pci_hook_interrupt(xhci_local.platform.pci, xhci_irq, &xhci_local)
        == PCI_SUCCESSFUL;
    if (!xhci_local.have_irq)
        KINFO(("xhci: PCI IRQ unavailable, polling completions\n"));
}
