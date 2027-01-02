/*
 * ucd_xhci.h - xHCI USB host controller driver
 *
 * This file is distributed under the GPL, version 2 or at your
 * option any later version.  See doc/license.txt for details.
 */

#ifndef UCD_XHCI_H
#define UCD_XHCI_H

void xhci_init(void);
void xhci_poll(void);

#endif /* UCD_XHCI_H */
