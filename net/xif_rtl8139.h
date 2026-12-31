/* Native XIF interface for the PC RTL8139. GPL version 2 or later. */
#ifndef PTOS_XIF_RTL8139_H
#define PTOS_XIF_RTL8139_H

#include "portab.h"

#define RTL8139_VENDOR 0x10ecU
#define RTL8139_DEVICE 0x8139U

/* This polled driver is owned by the scheduler root. */
ULONG xif_rtl8139_start(void);
BOOL xif_rtl8139_poll(void);
BOOL xif_rtl8139_stop(void);
void xif_rtl8139_probe(void);
void xif_rtl8139_probe_rx_records(void);

#endif
