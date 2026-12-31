/* Scheduler hooks for the private lwIP loopback fixture. */
#ifndef PTOS_LWIP_CORE_H
#define PTOS_LWIP_CORE_H

#include "portab.h"

/* Arm a dedicated test launch from the boot controller. */
void lwip_core_arm(void);
BOOL lwip_core_armed(void);
BOOL lwip_core_qualified(void);

struct netif;
struct netif *lwip_test_loopback(void);
/* The sole THREAD in the armed launch participates before entering user mode. */
void lwip_core_qualify(void);
BOOL lwip_core_active(void);
/* Root service runs one batch. TRUE means more packets can run this turn. */
BOOL lwip_core_run(BOOL after_idle);

#endif
