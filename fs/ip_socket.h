/* Shared XFS IP socket helpers. GPL version 2 or later. */
#ifndef PTOS_IP_SOCKET_H
#define PTOS_IP_SOCKET_H

#include "ip_socket_name.h"
#include "socket_dispatch.h"

BOOL ip_socket_can_wait(void);
ULONG ip_socket_address_size(ULONG family);
LONG ip_socket_read_name(ULONG family, ULONG address, ULONG length, BOOL bind, IP_SOCKET_NAME *name);
LONG ip_socket_write_name(ULONG family, SOCKET_ADDRESS_OUTPUT *out, const IP_SOCKET_NAME *name);
LONG ip_socket_read_v6only(ULONG family, const SOCKET_OPTION_ARGS *option, LONG *value);

typedef struct {
    SOCKET_IO payload;
    KPROC_USER_COPY scalar, header;
    SOCKET_ADDRESS_OUTPUT address;
    PTOS_SOCKET_IOV *vectors;
    ULONG name, name_length;
} IP_SOCKET_IO;

LONG ip_socket_prepare_io(IP_SOCKET_IO *io, const SOCKET_MESSAGE_ARGS *args,
                          ULONG family, unsigned limit, BOOL datagram, BOOL wide, BOOL kernel);
LONG ip_socket_finish_receive(IP_SOCKET_IO *io, ULONG family, const IP_SOCKET_NAME *peer,
                              ULONG flags, LONG result_flags);
void ip_socket_release_io(IP_SOCKET_IO *io);

#endif
