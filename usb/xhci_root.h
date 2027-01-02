/*
 * xhci_root.h - USB requests for the xHCI virtual root hub
 * GPL version 2 or later.
 */
#ifndef XHCI_ROOT_H
#define XHCI_ROOT_H

struct control_msg;

long xhci_root_control(volatile UBYTE *op, unsigned ports, struct control_msg *msg);

#endif
