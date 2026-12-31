/* XIF Ethernet II framing and admission. GPL version 2 or later. */
#include "emutos.h"
#include "gemerror.h"
#include "string.h"
#include "xif_internal.h"

#define ETHER_TYPE_OFFSET (2 * PTOS_XIF_ETH_ADDR_SIZE)
#define ETHER_TYPE_MIN 0x0600

static LONG packet_length(const BUF *buf)
{
    uintptr_t data = (uintptr_t)buf->data;
    uintptr_t start = (uintptr_t)buf->dstart;
    uintptr_t end = (uintptr_t)buf->dend;

    if (buf->buflen < sizeof(*buf) || buf->buflen > sizeof(*buf) + PTOS_XIF_BUF_CAPACITY ||
        start < data || end < start || end - data > buf->buflen - sizeof(*buf))
        return EINVAL;
    return end - start;
}

static UWORD ether_type(const UBYTE *header)
{
    return ((UWORD)header[ETHER_TYPE_OFFSET] << 8) | header[ETHER_TYPE_OFFSET + 1];
}

BUF *_cdecl eth_build_hdr(BUF *buf, struct netif *nif, const char *destination, short type)
{
    LONG length = packet_length(buf);
    BUF *frame;
    UBYTE *header;
    UBYTE target[PTOS_XIF_ETH_ADDR_SIZE];

    if (!nif || nif->hwtype != HWTYPE_ETH || nif->hwlocal.len != PTOS_XIF_ETH_ADDR_SIZE ||
        !destination || (UWORD)type < ETHER_TYPE_MIN || length < 0 ||
        (ULONG)length > nif->mtu || length > PTOS_XIF_ETH_MTU_MAX) {
        buf_deref(buf, BUF_NORMAL);
        return NULL;
    }
    memcpy(target, destination, sizeof(target));
    frame = buf_reserve(buf, PTOS_XIF_ETH_HEADER_SIZE, BUF_RESERVE_START);
    if (!frame) {
        buf_deref(buf, BUF_NORMAL);
        return NULL;
    }
    frame->dstart -= PTOS_XIF_ETH_HEADER_SIZE;
    header = (UBYTE *)frame->dstart;
    memcpy(header, target, sizeof(target));
    memcpy(header + PTOS_XIF_ETH_ADDR_SIZE, nif->hwlocal.adr.bytes, PTOS_XIF_ETH_ADDR_SIZE);
    header[ETHER_TYPE_OFFSET] = (UWORD)type >> 8;
    header[ETHER_TYPE_OFFSET + 1] = (UBYTE)type;
    frame->ethernet_stripped = FALSE;
    return frame;
}

short _cdecl eth_remove_hdr(BUF *buf)
{
    UWORD type;
    LONG length = packet_length(buf);

    if (buf->ethernet_stripped || length < PTOS_XIF_ETH_HEADER_SIZE ||
        length > PTOS_XIF_ETH_HEADER_SIZE + PTOS_XIF_ETH_MTU_MAX)
        return 0;
    type = ether_type((const UBYTE *)buf->dstart);
    if (type < ETHER_TYPE_MIN)
        return 0;
    memcpy(buf->ethernet_header, buf->dstart, sizeof(buf->ethernet_header));
    buf->ethernet_stripped = TRUE;
    buf->dstart += PTOS_XIF_ETH_HEADER_SIZE;
    return (short)type;
}

static LONG frame_payload_length(const BUF *buf)
{
    LONG length = packet_length(buf);

    if (buf->ethernet_stripped || length < PTOS_XIF_ETH_HEADER_SIZE)
        return EINVAL;
    if (length > PTOS_XIF_ETH_HEADER_SIZE + PTOS_XIF_ETH_MTU_MAX)
        return EMSGSIZE;
    if (ether_type((const UBYTE *)buf->dstart) < ETHER_TYPE_MIN)
        return EOPNOTSUPP;
    return length - PTOS_XIF_ETH_HEADER_SIZE;
}

LONG ptos_xif_input_frame(struct netif *nif, BUF *buf)
{
    LONG length;

    if (!buf)
        return EINVAL;
    length = frame_payload_length(buf);
    if (length < 0) {
        xif_input_error(nif);
        buf_deref(buf, BUF_ATOMIC);
        return length;
    }
    return xif_enqueue_frame(nif, buf, length);
}

LONG ptos_xif_send_frame(ULONG id, BUF *buf)
{
    LONG length;

    if (!buf)
        return EINVAL;
    length = frame_payload_length(buf);
    if (length < 0) {
        xif_output_error(id);
        buf_deref(buf, BUF_NORMAL);
        return length;
    }
    return xif_transmit_frame(id, buf, length);
}

short _cdecl if_input(struct netif *nif, BUF *buf, long delay, short type)
{
    BUF *frame;
    LONG length;

    /* Each admission is immediate. The receiver drains the queue later. */
    UNUSED(delay);
    if (!buf)
        return EINVAL;
    length = packet_length(buf);
    if (!buf->ethernet_stripped || (UWORD)type < ETHER_TYPE_MIN ||
        ether_type(buf->ethernet_header) != (UWORD)type || length < 0) {
        xif_input_error(nif);
        buf_deref(buf, BUF_ATOMIC);
        return EINVAL;
    }
    if (length > PTOS_XIF_ETH_MTU_MAX) {
        xif_input_error(nif);
        buf_deref(buf, BUF_ATOMIC);
        return EMSGSIZE;
    }
    frame = buf_reserve(buf, PTOS_XIF_ETH_HEADER_SIZE, BUF_RESERVE_START);
    if (!frame) {
        xif_input_error(nif);
        buf_deref(buf, BUF_ATOMIC);
        return ENSMEM;
    }
    frame->dstart -= PTOS_XIF_ETH_HEADER_SIZE;
    memcpy(frame->dstart, frame->ethernet_header, sizeof(frame->ethernet_header));
    frame->ethernet_stripped = FALSE;
    return xif_enqueue_frame(nif, frame, length);
}
