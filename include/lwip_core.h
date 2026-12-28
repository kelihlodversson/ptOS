/* Scheduler hooks for the private lwIP loopback fixture. */
#ifndef PTOS_LWIP_CORE_H
#define PTOS_LWIP_CORE_H

#include "portab.h"

/* The first native THREAD participates in the fixture before entering user mode. */
void lwip_core_qualify(void);
/* Root service runs one batch. TRUE means more packets can run this turn. */
BOOL lwip_core_run(BOOL after_idle);

#endif
