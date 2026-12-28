/* XFS descriptions for the isolated UDP engine. GPL version 2 or later. */
#include "emutos.h"
#include "bdosstub.h"
#include "fpipe.h"
#include "fpoll_kernel.h"
#include "gemerror.h"
#include "ksched.h"
#include "ksched_sequence.h"
#include "lwip_udp.h"
#include "socket_dispatch.h"
#include "string.h"
#include "unix_socket_abi.h"
#include "user_callback.h"

typedef struct {
    XFS_FILE file;
    LWIP_UDP_SOCKET *udp;
    ULONG family;
} UDP_FILE;

typedef union {
    PTOS_SOCKADDR_IN v4;
    PTOS_SOCKADDR_IN6 v6;
} UDP_ADDRESS;

typedef struct {
    UDP_FILE *file;
    const SOCKET_ENDPOINT *endpoint;
} UDP_WAIT;

static BOOL command_allowed(void)
{
#if CONF_WITH_USER_CALLBACKS
    if (user_callback_active())
        return FALSE;
#endif
    return ksched_spawn_allowed() && ksched_exit_thread(run);
}

static ULONG address_size(const UDP_FILE *file)
{
    return file->family == PTOS_AF_INET6 ? sizeof(PTOS_SOCKADDR_IN6) : sizeof(PTOS_SOCKADDR_IN);
}

static LONG read_name(const UDP_FILE *file, ULONG address, ULONG length, BOOL bind, LWIP_UDP_NAME *name)
{
    static const UBYTE zero[16] = {0};
    static const UBYTE loop4[4] = {127, 0, 0, 1};
    static const UBYTE loop6[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    UDP_ADDRESS value;
    const UBYTE *bytes, *loop;
    unsigned size;
    LONG rc;

    if (length != address_size(file))
        return EINVAL;
    rc = socket_copy_user(address, &value, length, FALSE);
    if (rc != E_OK)
        return rc;
    if (value.v4.family != file->family)
        return EAFNOSUPPORT;
    if (file->family == PTOS_AF_INET6) {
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
    if (memcmp(bytes, loop, size) && (!bind || memcmp(bytes, zero, size)))
        return EACCDN;
    memset(name, 0, sizeof(*name));
    name->port = ((UWORD)value.v4.port[0] << 8) | value.v4.port[1];
    memcpy(name->address, bytes, size);
    return name->port || bind ? E_OK : EINVAL;
}

static LONG write_name(const UDP_FILE *file, SOCKET_ADDRESS_OUTPUT *out, const LWIP_UDP_NAME *name)
{
    UDP_ADDRESS value = {0};

    if (file->family == PTOS_AF_INET6) {
        value.v6.family = PTOS_AF_INET6;
        value.v6.port[0] = name->port >> 8;
        value.v6.port[1] = name->port;
        memcpy(value.v6.address, name->address, sizeof(value.v6.address));
    } else {
        value.v4.family = PTOS_AF_INET;
        value.v4.port[0] = name->port >> 8;
        value.v4.port[1] = name->port;
        memcpy(value.v4.address, name->address, sizeof(value.v4.address));
    }
    return socket_write_address(out, &value, address_size(file));
}

static BOOL fd_invalid(const SOCKET_ENDPOINT *endpoint)
{
    return endpoint && socket_endpoint_invalid(endpoint);
}

static BOOL receive_ready(void *argument)
{
    const UDP_WAIT *wait = argument;

    return fd_invalid(wait->endpoint) || lwip_udp_peek(wait->file->udp) ||
        (wait->file->file.fp.flags & GEMDOS_O_NDELAY);
}

static LONG receive_wait(UDP_WAIT *wait, ULONG flags)
{
    KSCHED_WAIT_OBSERVATION observation;

    for (;;) {
        KSCHED_WAIT_RESULT status;

        fpoll_observe(&observation);
        if (ksched_cancellation_pending())
            return EACCDN;
        if (fd_invalid(wait->endpoint))
            return EIHNDL;
        if (lwip_udp_peek(wait->file->udp))
            return E_OK;
        if ((flags & PTOS_MSG_DONTWAIT) || (wait->file->file.fp.flags & GEMDOS_O_NDELAY) ||
            !command_allowed())
            return EAGAIN;
        status = ksched_wait_signal_observed(receive_ready, wait, &observation);
        if (status != KSCHED_WAIT_READY)
            return status == KSCHED_WAIT_SIGNAL ? EINTR : EACCDN;
    }
}

static LONG receive_datagram(UDP_FILE *file, const SOCKET_ENDPOINT *endpoint, void *kernel,
                             ULONG buffer, ULONG length, ULONG flags, ULONG name, ULONG namelen)
{
    UDP_WAIT wait = {file, endpoint};
    SOCKET_ADDRESS_OUTPUT output = {0};
    KPROC_USER_COPY copy = {0};
    const LWIP_UDP_RECORD *record;
    ULONG bytes;
    LONG rc;

    if (flags & ~(PTOS_MSG_PEEK | PTOS_MSG_DONTWAIT | PTOS_MSG_TRUNC))
        return EOPNOTSUPP;
    if ((LONG)length < 0)
        return EINVAL;
    if (length > LWIP_UDP_PAYLOAD)
        length = LWIP_UDP_PAYLOAD;
    rc = socket_prepare_address(&output, name, namelen, address_size(file));
    if (rc == E_OK && length && !kernel)
        rc = kproc_user_copy_begin(&copy, buffer, length, TRUE);
    if (rc == E_OK)
        rc = receive_wait(&wait, flags);
    if (rc == E_OK) {
        /* All ranges are pinned. The worker cannot run while this task
         * copies from the ring and commits consumption on the boot CPU. */
        record = lwip_udp_peek(file->udp);
        bytes = length < record->length ? length : record->length;
        if (kernel)
            memcpy(kernel, record->data, bytes);
        else if (bytes && !kproc_user_copy_range(&copy, 0, (void *)record->data, bytes))
            rc = EIMBA;
        if (rc == E_OK)
            rc = write_name(file, &output, &record->source);
        if (rc == E_OK) {
            rc = flags & PTOS_MSG_TRUNC ? record->length : bytes;
            if (!(flags & PTOS_MSG_PEEK))
                lwip_udp_pop(file->udp);
        }
    }
    kproc_user_copy_end(&copy);
    socket_release_address(&output);
    return rc;
}

static LONG send_datagram(UDP_FILE *file, const SOCKET_ENDPOINT *endpoint, const void *kernel,
                          ULONG buffer, ULONG length, ULONG flags, ULONG name, ULONG namelen)
{
    LWIP_UDP_NAME dest;
    UBYTE staging[LWIP_UDP_PAYLOAD];
    LONG rc;

    if (flags & ~(PTOS_MSG_DONTWAIT | PTOS_MSG_NOSIGNAL))
        return EOPNOTSUPP;
    if ((LONG)length < 0 || (!name && namelen))
        return EINVAL;
    if (!command_allowed())
        return EAGAIN;
    if (length > sizeof(staging))
        return EMSGSIZE;
    if (name) {
        rc = read_name(file, name, namelen, FALSE, &dest);
        if (rc != E_OK)
            return rc;
    }
    if (!kernel && length) {
        rc = socket_copy_user(buffer, staging, length, FALSE);
        if (rc != E_OK)
            return rc;
    }
    if (fd_invalid(endpoint))
        return EIHNDL;
    if (ksched_cancellation_pending())
        return EACCDN;
    return lwip_udp_send(file->udp, name ? &dest : NULL, kernel ? kernel : staging, length);
}

static long _cdecl udp_read(FILEPTR *fp, char *buffer, long length)
{
    if (length <= 0)
        return length ? EINVAL : E_OK;
    return receive_datagram((UDP_FILE *)fp, NULL, buffer, 0,
                           length > LWIP_UDP_PAYLOAD ? LWIP_UDP_PAYLOAD : length, 0, 0, 0);
}

static long _cdecl udp_write(FILEPTR *fp, const char *buffer, long length)
{
    if (length < 0)
        return EINVAL;
    if (length > LWIP_UDP_PAYLOAD)
        return EMSGSIZE;
    return send_datagram((UDP_FILE *)fp, NULL, buffer, 0, length, 0, 0, 0);
}

static long _cdecl udp_user_transfer(FILEPTR *fp, BOOL write, ULONG address, LONG length)
{
    if (length < 0)
        return EINVAL;
    if (write)
        return send_datagram((UDP_FILE *)fp, NULL, NULL, address, length, 0, 0, 0);
    return length ? receive_datagram((UDP_FILE *)fp, NULL, NULL, address, length, 0, 0, 0) : E_OK;
}

static long _cdecl udp_seek(FILEPTR *fp, long offset, int whence)
{
    UNUSED(fp);
    UNUSED(offset);
    UNUSED(whence);
    return E_SEEK;
}

static long _cdecl udp_close(FILEPTR *fp, int pid)
{
    UDP_FILE *file = (UDP_FILE *)fp;

    UNUSED(pid);
    if (file->udp)
        lwip_udp_close(file->udp);
    return E_OK;
}

static long _cdecl udp_ready(const FILEPTR *fp, UWORD events)
{
    const UDP_FILE *file = (const UDP_FILE *)fp;
    UWORD ready = FS_READY_WRITE;

    if (lwip_udp_peek(file->udp))
        ready |= FS_READY_READ;
    return ready & events;
}

static long _cdecl udp_ioctl_spec(const FILEPTR *fp, UWORD command, XFS_IOCTL_SPEC *spec)
{
    UNUSED(fp);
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

static long _cdecl udp_ioctl(FILEPTR *fp, UWORD command, void *value, ULONG size)
{
    LONG *out = value;
    const LWIP_UDP_RECORD *record;

    if (size != sizeof(*out))
        return EINVAL;
    switch (command) {
    case GEMDOS_F_SETFL:
        fp->flags = (fp->flags & ~GEMDOS_O_NDELAY) | (*out & GEMDOS_O_NDELAY);
        fpoll_notify();
        return E_OK;
    case GEMDOS_FIONREAD:
        record = lwip_udp_peek(((UDP_FILE *)fp)->udp);
        *out = record ? record->length : 0;
        return E_OK;
    case GEMDOS_FIONWRITE:
        *out = LWIP_UDP_PAYLOAD;
        return E_OK;
    case GEMDOS_FIOEXCEPT:
        *out = 0;
        return E_OK;
    default:
        return EINVFN;
    }
}

static const DEVDRV udp_device = {
    .read = udp_read,
    .write = udp_write,
    .lseek = udp_seek,
    .close = udp_close
};

static const struct ptos_xfs_extensions udp_extensions = {
    .version = PTOS_XFS_EXT_VERSION,
    .size = sizeof(udp_extensions),
    .ready = udp_ready,
    .ioctl_spec = udp_ioctl_spec,
    .ioctl = udp_ioctl,
    .flags = PTOS_XFS_STREAM_IO | PTOS_XFS_CONCURRENT_IO,
    .user_transfer = udp_user_transfer,
    .device_mode = XFS_IFSOCK | 0600
};

static LONG udp_create(ULONG family, ULONG type, ULONG protocol, BOOL pair, ULONG output, PROCESS_FD max_fd)
{
    KSCHED_CLEANUP_SCOPE cleanup = {0};
    UDP_FILE *file;
    LONG rc;

    UNUSED(output);
    if (pair)
        return EOPNOTSUPP;
    if (type != PTOS_SOCK_DGRAM)
        return ESOCKTNOSUPPORT;
    if (protocol && protocol != PTOS_IPPROTO_UDP)
        return EPROTONOSUPPORT;
    if (!command_allowed())
        return EAGAIN;
    if (ksched_cancellation_pending())
        return EACCDN;
    file = ptos_xfs_alloc(sizeof(*file));
    if (!file)
        return ENSMEM;
    memset(file, 0, sizeof(*file));
    file->file.fp.links = 1;
    file->file.fp.flags = RW_MODE;
    file->file.fp.dev = (DEVDRV *)&udp_device;
    file->file.extensions = &udp_extensions;
    file->family = family;
    ksched_cleanup_begin(&cleanup);
    rc = lwip_udp_open(family, &file->udp);
    if (rc == E_OK)
        rc = xfs_publish_file(&file->file, FALSE, GEMDOS_FD_CLOEXEC, max_fd);
    if (rc < 0)
        xfs_close_file(&file->file);
    ksched_cleanup_end(&cleanup);
    return rc;
}

static LONG udp_getname(UDP_FILE *file, const SOCKET_ENDPOINT *endpoint, BOOL peer,
                       ULONG address, ULONG length)
{
    SOCKET_ADDRESS_OUTPUT output = {0};
    LWIP_UDP_NAME name;
    LONG rc;

    if (!command_allowed())
        return EAGAIN;
    rc = socket_prepare_address(&output, address, length, address_size(file));
    if (rc == E_OK)
        rc = fd_invalid(endpoint) ? EIHNDL : lwip_udp_name(file->udp, peer, &name);
    if (rc == E_OK)
        rc = write_name(file, &output, &name);
    socket_release_address(&output);
    return rc;
}

static LONG udp_call(const SOCKET_ENDPOINT *endpoint, const SOCKET_REQUEST *request, PROCESS_FD max_fd)
{
    UDP_FILE *file = (UDP_FILE *)endpoint->file;
    const SOCKET_MESSAGE_ARGS *message = &request->arg.message;
    const SOCKET_OPTION_ARGS *option = &request->arg.option;
    LWIP_UDP_NAME name;
    LONG rc, value;

    UNUSED(max_fd);
    switch (request->op) {
    case GEMDOS_FBIND:
    case GEMDOS_FCONNECT:
        if (!command_allowed())
            return EAGAIN;
        rc = read_name(file, request->arg.name.address, request->arg.name.length,
                       request->op == GEMDOS_FBIND, &name);
        if (rc != E_OK)
            return rc;
        if (fd_invalid(endpoint))
            return EIHNDL;
        if (ksched_cancellation_pending())
            return EACCDN;
        return request->op == GEMDOS_FBIND ? lwip_udp_bind(file->udp, &name) : lwip_udp_connect(file->udp, &name);
    case GEMDOS_FSENDTO:
        return send_datagram(file, endpoint, NULL, message->buffer, message->length,
                             message->flags, message->name, message->name_length);
    case GEMDOS_FRECVFROM:
        return receive_datagram(file, endpoint, NULL, message->buffer, message->length,
                                message->flags, message->name, message->name_length);
    case GEMDOS_FGETSOCKNAME:
    case GEMDOS_FGETPEERNAME:
        return udp_getname(file, endpoint, request->op == GEMDOS_FGETPEERNAME,
                           request->arg.name.address, request->arg.name.length);
    case GEMDOS_FGETSOCKOPT:
        if (option->level != PTOS_SOL_SOCKET)
            return ENOPROTOOPT;
        switch (option->name) {
        case PTOS_SO_TYPE: value = PTOS_SOCK_DGRAM; break;
        case PTOS_SO_ERROR: case PTOS_SO_ACCEPTCONN: value = 0; break;
        default: return ENOPROTOOPT;
        }
        return socket_write_option(option->value, option->length, &value, sizeof(value));
    case GEMDOS_FSETSOCKOPT:
        return ENOPROTOOPT;
    default:
        return EOPNOTSUPP;
    }
}

const SOCKET_BACKEND inet_socket_backend = {PTOS_AF_INET, &udp_device, udp_create, udp_call};
const SOCKET_BACKEND inet6_socket_backend = {PTOS_AF_INET6, &udp_device, udp_create, udp_call};
