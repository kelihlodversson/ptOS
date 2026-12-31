/* Private loopback test. THREAD observation and submission run outside the worker. */
#ifndef PTOS_LWIP_PROBE_H
#define PTOS_LWIP_PROBE_H

struct netif;
struct tcp_pcb;

void lwip_probe_arm_timers(void);
BOOL lwip_probe_check_timeouts(BOOL after_idle);
void lwip_probe_start(struct netif *loop, unsigned queue_limit);
void lwip_probe_observe_thread(unsigned queued);
void lwip_probe_commands(void);
BOOL lwip_probe_step(void);
void lwip_probe_tcp_retirement(struct tcp_pcb *retry, struct tcp_pcb *expire);
void lwip_probe_tcp_bind_rollback(void);

#endif
