/* Shared XFS IP address and message marshalling. GPL version 2 or later. */
#include "emutos.h"
#include "bdosstub.h"
#include "gemerror.h"
#include "ip_socket.h"
#include "fpipe.h"
#include "../net/lwip_commands.h"
#include "../net/lwip_xif.h"
#include "kheap.h"
#include "ksched.h"
#include "string.h"
#include "unix_socket_abi.h"
#include "user_callback.h"

typedef union {
    PTOS_SOCKADDR_IN v4;
    PTOS_SOCKADDR_IN6 v6;
} IP_ADDRESS;

BOOL ip_socket_can_wait(void)
{
#if CONF_WITH_USER_CALLBACKS
    if (user_callback_active())
        return FALSE;
#endif
    return ksched_spawn_allowed() && ksched_exit_thread(run);
}

long _cdecl ip_socket_ioctl_spec(const FILEPTR *fp, UWORD command, XFS_IOCTL_SPEC *spec)
{
    UNUSED(fp);
    if (ip_socket_interface_ioctl(command)) {
        spec->kind = command == PTOS_IP_IF_SET ? XFS_IOCTL_IN : XFS_IOCTL_INOUT;
        spec->size = sizeof(PTOS_IP_IF_CONFIG);
        return E_OK;
    }
    switch (command) {
    case GEMDOS_F_SETFL:
        spec->kind = XFS_IOCTL_SCALAR;
        spec->size = 0;
        return E_OK;
    case GEMDOS_FIONREAD:
    case GEMDOS_FIONWRITE:
    case GEMDOS_FIOEXCEPT:
        spec->kind = XFS_IOCTL_OUT;
        spec->size = sizeof(LONG);
        return E_OK;
    default:
        return EINVFN;
    }
}

struct interface_ioctl {
    UWORD command;
    PTOS_IP_IF_CONFIG *config; /* Kernel-owned XFS staging. */
};

static LONG interface_command(const LWIP_COMMAND_ARGS *args)
{
    const struct interface_ioctl *request = args->context;

    return lwip_xif_configure(request->command, request->config);
}

LONG ip_socket_configure_interface(UWORD command, void *value, ULONG size)
{
    struct interface_ioctl request = {command, value};
    KPROC_CREDENTIALS credentials;

    if (size != sizeof(PTOS_IP_IF_CONFIG) || !value)
        return EINVAL;
    if (command == PTOS_IP_IF_SET &&
        (!kproc_credentials(run, &credentials) || credentials.user.effective))
        return EACCDN;
    if (!ip_socket_can_wait())
        return EACCDN;
    return lwip_command_call(interface_command, &request);
}

ULONG ip_socket_address_size(ULONG family)
{
    return family == PTOS_AF_INET6 ? sizeof(PTOS_SOCKADDR_IN6) : sizeof(PTOS_SOCKADDR_IN);
}

LONG ip_socket_read_name(ULONG family, ULONG address, ULONG length, BOOL bind, IP_SOCKET_NAME *name)
{
    static const UBYTE zero[16] = {0};
    static const UBYTE loop4[4] = {127, 0, 0, 1};
    static const UBYTE loop6[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    static const UBYTE mapped[12] = {[10] = 0xff, [11] = 0xff};
    IP_ADDRESS value;
    const UBYTE *bytes, *loop;
    unsigned size;
    LONG rc;

    if (length != ip_socket_address_size(family))
        return EINVAL;
    rc = socket_copy_user(address, &value, length, FALSE);
    if (rc != E_OK)
        return rc;
    if (value.v4.family != family)
        return EAFNOSUPPORT;
    if (family == PTOS_AF_INET6) {
        if (value.v6.scope || memcmp(value.v6.flowinfo, zero, 4))
            return EINVAL;
        bytes = value.v6.address;
        loop = loop6;
        size = sizeof(loop6);
    } else {
        if (memcmp(value.v4.padding, zero, sizeof(value.v4.padding)))
            return EINVAL;
        bytes = value.v4.address;
        loop = loop4;
        size = sizeof(loop4);
    }
    if (memcmp(bytes, loop, size) && (!bind || memcmp(bytes, zero, size))) {
        if (family != PTOS_AF_INET6 || memcmp(bytes, mapped, sizeof(mapped)) ||
            (memcmp(bytes + sizeof(mapped), loop4, sizeof(loop4)) &&
             (!bind || memcmp(bytes + sizeof(mapped), zero, sizeof(loop4)))))
            return EACCDN;
    }
    memset(name, 0, sizeof(*name));
    name->port = ((UWORD)value.v4.port[0] << 8) | value.v4.port[1];
    memcpy(name->address, bytes, size);
    return name->port || bind ? E_OK : EINVAL;
}

static LONG decode_option(ULONG family, BOOL stream, const SOCKET_OPTION_ARGS *args,
                           IP_SOCKET_OPTION *option)
{
    switch (args->level) {
    case PTOS_SOL_SOCKET:
        switch (args->name) {
        case PTOS_SO_REUSEADDR: *option = IP_OPTION_REUSEADDR; return E_OK;
        case PTOS_SO_SNDBUF: *option = IP_OPTION_SNDBUF; return E_OK;
        case PTOS_SO_RCVBUF: *option = IP_OPTION_RCVBUF; return E_OK;
        case PTOS_SO_KEEPALIVE:
            if (stream) {
                *option = IP_OPTION_KEEPALIVE;
                return E_OK;
            }
            break;
        }
        break;
    case PTOS_IPPROTO_TCP:
        if (stream && args->name == PTOS_TCP_NODELAY) {
            *option = IP_OPTION_NODELAY;
            return E_OK;
        }
        break;
    case PTOS_IPPROTO_IPV6:
        if (family == PTOS_AF_INET6 && args->name == PTOS_IPV6_V6ONLY) {
            *option = IP_OPTION_V6ONLY;
            return E_OK;
        }
        break;
    }
    return ENOPROTOOPT;
}

LONG ip_socket_read_option(ULONG family, BOOL stream, const SOCKET_OPTION_ARGS *args,
                           IP_SOCKET_OPTION *option, LONG *value)
{
    LONG rc = decode_option(family, stream, args, option);

    if (rc != E_OK)
        return rc;
    if (args->length != sizeof(*value))
        return EINVAL;
    return socket_copy_user(args->value, value, sizeof(*value), FALSE);
}

LONG ip_socket_write_option(ULONG family, BOOL stream, const SOCKET_OPTION_ARGS *args,
                            const IP_SOCKET_OPTIONS *options)
{
    IP_SOCKET_OPTION option;
    LONG value;
    LONG rc = decode_option(family, stream, args, &option);

    if (rc != E_OK)
        return rc;
    switch (option) {
    case IP_OPTION_REUSEADDR: value = options->reuseaddr; break;
    case IP_OPTION_KEEPALIVE: value = options->keepalive; break;
    case IP_OPTION_NODELAY: value = options->nodelay; break;
    case IP_OPTION_SNDBUF: value = options->send_limit; break;
    case IP_OPTION_RCVBUF: value = options->receive_limit; break;
    case IP_OPTION_V6ONLY: value = options->v6only; break;
    default: return ENOPROTOOPT;
    }
    return socket_write_option(args->value, args->length, &value, sizeof(value));
}

static void pack_name(ULONG family, IP_ADDRESS *value, const IP_SOCKET_NAME *name)
{
    memset(value, 0, sizeof(*value));
    if (family == PTOS_AF_INET6) {
        value->v6.family = PTOS_AF_INET6;
        value->v6.port[0] = name->port >> 8;
        value->v6.port[1] = name->port;
        memcpy(value->v6.address, name->address, sizeof(value->v6.address));
    } else {
        value->v4.family = PTOS_AF_INET;
        value->v4.port[0] = name->port >> 8;
        value->v4.port[1] = name->port;
        memcpy(value->v4.address, name->address, sizeof(value->v4.address));
    }
}

LONG ip_socket_write_name(ULONG family, SOCKET_ADDRESS_OUTPUT *out, const IP_SOCKET_NAME *name)
{
    IP_ADDRESS value;

    pack_name(family, &value, name);
    return socket_write_address(out, &value, ip_socket_address_size(family));
}

static LONG validate_address(const IP_SOCKET_IO *io, BOOL receive, BOOL datagram)
{
    if (!receive && (io->name || io->name_length)) {
        if (!datagram)
            return EISCONN;
        if (!io->name)
            return EINVAL;
    }
    return E_OK;
}

static LONG prepare_vector(IP_SOCKET_IO *io, const SOCKET_MESSAGE_ARGS *args,
                           ULONG family, unsigned limit, BOOL datagram, BOOL wide)
{
    PTOS_SOCKET_MSG header;
    unsigned fd_bytes = wide ? sizeof(PROCESS_FD) : sizeof(WORD);
    unsigned i;
    LONG rc;

    rc = socket_copy_user(args->buffer, &header, sizeof(header), FALSE);
    if (rc != E_OK)
        return rc;
    if (header.iovlen < 0 || header.iovlen > PTOS_SOCKET_IOV_MAX || header.namelen < 0)
        return EINVAL;
    if (args->flags & PTOS_MSG_RIGHTS) {
        if (header.rightslen < 0 || header.rightslen % fd_bytes || (!header.rights && header.rightslen))
            return EINVAL;
        if (!args->receive && header.rightslen)
            return EOPNOTSUPP;
    }
    io->name = header.name;
    io->name_length = header.namelen;
    rc = validate_address(io, args->receive, datagram);
    if (rc != E_OK)
        return rc;
    if (header.iovlen) {
        unsigned bytes = header.iovlen * sizeof(*io->vectors);

        io->vectors = kalloc(bytes);
        if (!io->vectors)
            return ENSMEM;
        rc = socket_copy_user(header.iov, io->vectors, bytes, FALSE);
        if (rc != E_OK)
            return rc;
        io->payload.iov = io->vectors;
        io->payload.count = header.iovlen;
    }
    rc = socket_measure_io(&io->payload, limit, datagram && !args->receive);
    if (rc != E_OK)
        return rc;
    if (!args->receive && (datagram || io->payload.length) && !ip_socket_can_wait())
        return EAGAIN;
    if (args->receive) {
        unsigned bytes = sizeof(header) + (args->flags & PTOS_MSG_RESULT ? sizeof(LONG) : 0);

        rc = kproc_user_copy_begin(&io->header, args->buffer, bytes, TRUE);
        if (rc != E_OK)
            return rc;
        if (io->name && io->name_length) {
            ULONG size = ip_socket_address_size(family);

            io->address.capacity = io->name_length < size ? io->name_length : size;
            rc = kproc_user_copy_begin(&io->address.name, io->name, io->address.capacity, TRUE);
            if (rc != E_OK)
                return rc;
        }
    }
    /* Check every declared span. Only the bytes that this call can move
     * need to be made resident and pinned. */
    for (i = 0; i < io->payload.count; i++)
        if (io->vectors[i].len &&
            !kproc_user_access(run, io->vectors[i].base, io->vectors[i].len, args->receive))
            return EIMBA;
    return socket_prepare_io(&io->payload, args->receive);
}

LONG ip_socket_prepare_io(IP_SOCKET_IO *io, const SOCKET_MESSAGE_ARGS *args,
                          ULONG family, unsigned limit, BOOL datagram, BOOL wide, BOOL kernel)
{
    ULONG permitted = PTOS_MSG_DONTWAIT;
    ULONG length = args->length;
    LONG rc;

    if (args->receive) {
        permitted |= PTOS_MSG_PEEK;
        if (datagram)
            permitted |= PTOS_MSG_TRUNC;
        if (args->vector)
            permitted |= PTOS_MSG_RIGHTS | PTOS_MSG_RESULT | PTOS_MSG_CMSG_CLOEXEC;
    } else {
        permitted |= PTOS_MSG_NOSIGNAL;
        if (args->vector)
            permitted |= PTOS_MSG_RIGHTS;
    }
    if (args->flags & ~permitted)
        return EOPNOTSUPP;
    if (args->vector)
        return prepare_vector(io, args, family, limit, datagram, wide);
    if ((LONG)length < 0)
        return EINVAL;
    io->name = args->name;
    io->name_length = args->name_length;
    rc = validate_address(io, args->receive, datagram);
    if (rc != E_OK || (!length && !datagram))
        return rc;
    if (!args->receive) {
        if (!ip_socket_can_wait())
            return EAGAIN;
        if (datagram && length > limit)
            return EMSGSIZE;
    } else {
        rc = socket_prepare_address(&io->address, io->name, io->name_length,
                                    ip_socket_address_size(family));
        if (rc != E_OK)
            return rc;
    }
    io->payload.length = length < limit ? length : limit;
    if (!io->payload.length || kernel)
        return E_OK;
    io->payload.copies = &io->scalar;
    io->payload.prepared = 1;
    return kproc_user_copy_begin(&io->scalar, args->buffer, io->payload.length, args->receive);
}

LONG ip_socket_finish_receive(IP_SOCKET_IO *io, ULONG family, const IP_SOCKET_NAME *peer,
                              ULONG flags, LONG result_flags)
{
    LONG rightslen = 0, namelen = 0;

    if (!io->header.active)
        return peer ? ip_socket_write_name(family, &io->address, peer) : E_OK;
    if (peer && io->name) {
        IP_ADDRESS address;

        namelen = ip_socket_address_size(family);
        pack_name(family, &address, peer);
        if (io->address.capacity &&
            !kproc_user_copy_range(&io->address.name, 0, &address, io->address.capacity))
            return EIMBA;
    }
    if (!kproc_user_copy_range(&io->header, offsetof(PTOS_SOCKET_MSG, namelen), &namelen, sizeof(namelen)) ||
        !kproc_user_copy_range(&io->header, offsetof(PTOS_SOCKET_MSG, rightslen), &rightslen, sizeof(rightslen)) ||
        ((flags & PTOS_MSG_RESULT) &&
         !kproc_user_copy_range(&io->header, sizeof(PTOS_SOCKET_MSG), &result_flags, sizeof(result_flags))))
        return EIMBA;
    return E_OK;
}

void ip_socket_release_io(IP_SOCKET_IO *io)
{
    if (io->vectors) {
        socket_release_io(&io->payload);
        kfree(io->vectors);
    } else {
        kproc_user_copy_end(&io->scalar);
    }
    socket_release_address(&io->address);
    kproc_user_copy_end(&io->header);
}
