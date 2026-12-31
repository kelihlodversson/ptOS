/* Kernel configuration shared by the IP socket adapters and worker. */
#ifndef PTOS_IP_SOCKET_OPTIONS_H
#define PTOS_IP_SOCKET_OPTIONS_H

#include "portab.h"

typedef enum {
    IP_OPTION_REUSEADDR, IP_OPTION_KEEPALIVE, IP_OPTION_NODELAY,
    IP_OPTION_SNDBUF, IP_OPTION_RCVBUF, IP_OPTION_V6ONLY
} IP_SOCKET_OPTION;

typedef struct {
    unsigned send_limit, receive_limit;
    BOOL reuseaddr, keepalive, nodelay, v6only;
} IP_SOCKET_OPTIONS;

#endif
