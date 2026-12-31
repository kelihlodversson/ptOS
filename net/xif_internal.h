#ifndef PTOS_XIF_INTERNAL_H
#define PTOS_XIF_INTERNAL_H

#include "ptos_xif.h"

/* Accept only a frame that has passed the Ethernet checks. Always consumes buf. */
LONG xif_enqueue_frame(struct netif *nif, BUF *buf, unsigned payload_length);
LONG xif_transmit_frame(ULONG id, BUF *buf, unsigned payload_length);
void xif_input_error(struct netif *nif);
void xif_output_error(ULONG id);

#endif
