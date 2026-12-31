/* Native raw lwIP profile. GPL version 2 or later. */
#ifndef PTOS_LWIPOPTS_H
#define PTOS_LWIPOPTS_H

#include "config.h"

#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0

#define LWIP_IPV4 1
#define LWIP_IPV6 1
#define LWIP_IPV6_MLD 1
#define LWIP_IPV6_DHCP6 0
#define LWIP_IPV6_AUTOCONFIG 0
#define LWIP_ARP 1
#define LWIP_ICMP 1
#define LWIP_IGMP 1
#define LWIP_RAW 1
#define LWIP_TCP 1
#define LWIP_UDP 1
#define LWIP_HOOK_FILENAME "lwip_random.h"
#define LWIP_HOOK_TCP_ISN ptos_lwip_tcp_isn
#if CONF_WITH_NATIVE_IP
/* The native socket API does not expose SO_BROADCAST yet. Keep the
 * upstream send check active so UDP cannot transmit IPv4 broadcasts. */
#define IP_SOF_BROADCAST 1
#define LWIP_HOOK_IP4_ROUTE_SRC ptos_lwip_ip4_route
#define LWIP_HOOK_IP6_ROUTE ptos_lwip_ip6_route
#endif
#define LWIP_DHCP 0
#define LWIP_DNS 0
#define LWIP_AUTOIP 0
#define IP_REASSEMBLY 0
#define IP_FRAG 0
#define LWIP_IPV6_REASS 0
#define LWIP_IPV6_FRAG 0

/* The ptOS loopback netif stages packets in its own bounded worker queue. */
#define LWIP_HAVE_LOOPIF 0
#define LWIP_NETIF_LOOPBACK 0

#define MEM_ALIGNMENT __SIZEOF_POINTER__
#define MEM_SIZE (12 * 1024)
#define MEMP_NUM_RAW_PCB 2
#define MEMP_NUM_UDP_PCB 4
#define MEMP_NUM_TCP_PCB 8
#define MEMP_NUM_TCP_PCB_LISTEN 2
#define MEMP_NUM_TCP_SEG 12
#define MEMP_NUM_SYS_TIMEOUT (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 2)
#define PBUF_POOL_SIZE 16
#define PBUF_POOL_BUFSIZE 640
#define TCP_MSS 512
#define TCP_QUEUE_OOSEQ 0
#define LWIP_TCP_PCB_NUM_EXT_ARGS 1
#define SO_REUSE 1

#endif
