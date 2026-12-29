/* Shared XFS IP socket helpers. GPL version 2 or later. */
#ifndef PTOS_IP_SOCKET_H
#define PTOS_IP_SOCKET_H

#include "ip_socket_name.h"
#include "socket_dispatch.h"

BOOL ip_socket_can_wait(void);
ULONG ip_socket_address_size(ULONG family);
LONG ip_socket_read_name(ULONG family, ULONG address, ULONG length, BOOL bind, IP_SOCKET_NAME *name);
LONG ip_socket_write_name(ULONG family, SOCKET_ADDRESS_OUTPUT *out, const IP_SOCKET_NAME *name);

#endif
