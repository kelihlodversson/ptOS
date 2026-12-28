/* Scheduler hooks for the private lwIP loopback fixture. */
#ifndef PTOS_LWIP_CORE_H
#define PTOS_LWIP_CORE_H

#include "portab.h"

/* Root service runs one batch. TRUE means more packets can run this turn. */
BOOL lwip_core_run(void);
/* Called after returning from a real scheduler idle with all tasks blocked. */
void lwip_core_note_idle(void);

#endif
