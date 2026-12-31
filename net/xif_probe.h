#ifndef PTOS_XIF_PROBE_H
#define PTOS_XIF_PROBE_H

#include "portab.h"

void xif_probe_registry(void);
ULONG xif_probe_projection_register(unsigned slot);
void xif_probe_projection_retire(unsigned slot);
void xif_probe_buffers(void);
void xif_probe_ethernet(void);
void xif_probe_dummyeth(void);
ULONG xif_probe_adapter_register(BOOL native_output);
void xif_probe_adapter_set_carrier(BOOL carrier);
void xif_probe_adapter_input(const void *frame, unsigned length, BOOL legacy);
unsigned xif_probe_adapter_solicitations(void);
unsigned xif_probe_adapter_replies(void);
void xif_probe_adapter_retire(void);
void xif_probe_config_device(void);

#endif
