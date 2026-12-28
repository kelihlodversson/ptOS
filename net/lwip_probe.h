/* Private loopback test. Only the THREAD observation runs outside the worker. */
#ifndef PTOS_LWIP_PROBE_H
#define PTOS_LWIP_PROBE_H

struct netif;

void lwip_probe_arm_timers(void);
BOOL lwip_probe_check_timeouts(BOOL after_idle);
void lwip_probe_start(struct netif *loop, unsigned queue_limit);
void lwip_probe_observe_thread(unsigned queued);
BOOL lwip_probe_step(void);

#endif
