/*
 * xhci_root.c - USB requests for the xHCI virtual root hub
 * GPL version 2 or later.
 */

#include "usb_global.h"
#include "usb.h"
#include "usb_api.h"
#include "usb_io.h"
#include "usbroothubdes.h"
#include "xhci_hw.h"
#include "xhci_root.h"

#define XHCI_ROOT_PORT_REQ (USB_TYPE_CLASS | USB_RECIP_OTHER)

static ULONG port_status(ULONG port)
{
    ULONG status = 0;
    ULONG change = 0;
    unsigned speed = (port & XHCI_PORTSC_SPEED_MASK) >> XHCI_PORTSC_SPEED_SHIFT;

    if (port & XHCI_PORTSC_CCS)
        status |= USB_PORT_STAT_CONNECTION;
    if (port & XHCI_PORTSC_PED)
        status |= USB_PORT_STAT_ENABLE;
    if (port & XHCI_PORTSC_PP)
        status |= USB_PORT_STAT_POWER;
    if (port & XHCI_PORTSC_PR)
        status |= USB_PORT_STAT_RESET;
    if (port & XHCI_PORTSC_OCA)
        status |= USB_PORT_STAT_OVERCURRENT;
    if (speed == 2)
        status |= USB_PORT_STAT_LOW_SPEED;
    else if (speed == 3)
        status |= USB_PORT_STAT_HIGH_SPEED;
    else if (speed == 4)
        status |= USB_PORT_STAT_SUPER_SPEED;
    if (port & XHCI_PORTSC_CSC)
        change |= USB_PORT_STAT_C_CONNECTION;
    if (port & XHCI_PORTSC_PEC)
        change |= USB_PORT_STAT_C_ENABLE;
    if (port & XHCI_PORTSC_OCC)
        change |= USB_PORT_STAT_C_OVERCURRENT;
    if (port & XHCI_PORTSC_PRC)
        change |= USB_PORT_STAT_C_RESET;
    return cpu2le32(status | (change << 16));
}

static BOOL port_feature(volatile UBYTE *port, UWORD feature, BOOL set)
{
    ULONG safe = in_le32(port) & (XHCI_PORTSC_PP | XHCI_PORTSC_WAKE_ENABLE);

    if (set) {
        switch (feature) {
        case USB_PORT_FEAT_POWER: safe |= XHCI_PORTSC_PP; break;
        case USB_PORT_FEAT_RESET: safe |= XHCI_PORTSC_PR; break;
        default: return FALSE;
        }
    } else {
        switch (feature) {
        case USB_PORT_FEAT_C_CONNECTION: safe |= XHCI_PORTSC_CSC; break;
        case USB_PORT_FEAT_ENABLE: safe |= XHCI_PORTSC_PED; break;
        case USB_PORT_FEAT_C_ENABLE: safe |= XHCI_PORTSC_PEC; break;
        case USB_PORT_FEAT_C_OVER_CURRENT: safe |= XHCI_PORTSC_OCC; break;
        case USB_PORT_FEAT_C_RESET: safe |= XHCI_PORTSC_PRC; break;
        case USB_PORT_FEAT_POWER: safe &= ~XHCI_PORTSC_PP; break;
        default: return FALSE;
        }
    }

    out_le32(port, safe);
    return TRUE;
}

long xhci_root_control(volatile UBYTE *op, unsigned ports, struct control_msg *msg)
{
    const struct devrequest *setup = msg->setup;
    UWORD value = le2cpu16(setup->value);
    unsigned type = setup->requesttype & ~USB_DIR_IN;
    unsigned index = le2cpu16(setup->index);
    const void *data = NULL;
    unsigned length = 0;
    ULONG status = 0;
    UBYTE hub[] = {11, USB_DT_HUB, 0, 0, 0, 1, 0, 0, 0, 0xff, 0xff};
    volatile UBYTE *port = NULL;

    if (type == XHCI_ROOT_PORT_REQ) {
        if (!index || index > ports)
            goto stall;
        port = op + XHCI_OP_PORTSC(index - 1);
    }

    if (setup->requesttype & USB_DIR_IN) {
        switch (setup->request) {
        case USB_REQ_GET_STATUS:
            if (port)
                status = port_status(in_le32(port));
            else if (type == USB_RECIP_DEVICE)
                status = cpu2le32(1);
            data = &status;
            length = (port || type == USB_TYPE_CLASS) ? 4 : 2;
            break;
        case USB_REQ_GET_CONFIGURATION:
            status = cpu2le32(1);
            data = &status;
            length = 1;
            break;
        case USB_REQ_GET_DESCRIPTOR:
            switch (value >> 8) {
            case USB_DT_DEVICE:
                data = root_hub_dev_des;
                length = sizeof(root_hub_dev_des);
                break;
            case USB_DT_CONFIG:
                data = root_hub_config_des;
                length = sizeof(root_hub_config_des);
                break;
            case USB_DT_STRING:
                if ((value & 0xff) == 0) {
                    data = root_hub_str_index0;
                    length = sizeof(root_hub_str_index0);
                } else if ((value & 0xff) == 1) {
                    data = root_hub_str_index1;
                    length = sizeof(root_hub_str_index1);
                } else {
                    goto stall;
                }
                break;
            case USB_DT_HUB:
                hub[2] = ports;
                if (ports < 8) {
                    hub[0] = 9;
                    hub[8] = 0xff;
                }
                data = hub;
                length = hub[0];
                break;
            default:
                goto stall;
            }
            break;
        default:
            goto stall;
        }
    } else {
        switch (setup->request) {
        case USB_REQ_SET_ADDRESS:
        case USB_REQ_SET_CONFIGURATION:
            if (type != USB_RECIP_DEVICE)
                goto stall;
            break;
        case USB_REQ_CLEAR_FEATURE:
        case USB_REQ_SET_FEATURE:
            if (!port || !port_feature(port, value, setup->request == USB_REQ_SET_FEATURE))
                goto stall;
            break;
        default:
            goto stall;
        }
    }

    length = min3(length, (unsigned)msg->size, (unsigned)le2cpu16(setup->length));
    if (length)
        memcpy(msg->data, data, length);
    msg->dev->act_len = length;
    msg->dev->status = 0;
    return E_OK;

stall:
    msg->dev->act_len = 0;
    msg->dev->status = USB_ST_STALLED;
    return EGENRL;
}
