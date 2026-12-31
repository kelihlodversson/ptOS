/* Shared XFS IP socket helpers. GPL version 2 or later. */
#ifndef PTOS_IP_SOCKET_H
#define PTOS_IP_SOCKET_H

#include "ip_interface_abi.h"
#include "ip_socket_name.h"
#include "ptos_xfs.h"
#include "ip_socket_options.h"
#include "socket_dispatch.h"

static inline BOOL ip_socket_interface_ioctl(UWORD command)
{
    return command == PTOS_IP_IF_GET || command == PTOS_IP_IF_SET || command == PTOS_IP_IF_NEXT;
}

long _cdecl ip_socket_ioctl_spec(const FILEPTR *fp, UWORD command, XFS_IOCTL_SPEC *spec);
LONG ip_socket_configure_interface(UWORD command, void *value, ULONG size);
BOOL ip_socket_can_wait(void);
ULONG ip_socket_address_size(ULONG family);
LONG ip_socket_read_name(ULONG family, ULONG address, ULONG length, BOOL bind, IP_SOCKET_NAME *name);
LONG ip_socket_write_name(ULONG family, SOCKET_ADDRESS_OUTPUT *out, const IP_SOCKET_NAME *name);
LONG ip_socket_read_option(ULONG family, BOOL stream, const SOCKET_OPTION_ARGS *args,
                           IP_SOCKET_OPTION *option, LONG *value);
LONG ip_socket_write_option(ULONG family, BOOL stream, const SOCKET_OPTION_ARGS *args,
                            const IP_SOCKET_OPTIONS *options);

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
