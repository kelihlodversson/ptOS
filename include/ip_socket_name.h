/* Kernel form of an IPv4 or IPv6 socket name. GPL version 2 or later. */
#ifndef PTOS_IP_SOCKET_NAME_H
#define PTOS_IP_SOCKET_NAME_H

#include "portab.h"

typedef struct {
    UWORD port;
    UBYTE address[16];
} IP_SOCKET_NAME;

#endif
