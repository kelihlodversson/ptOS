/* XFS descriptions for native UDP sockets. GPL version 2 or later. */
#include "emutos.h"
#include "bdosstub.h"
#include "fpipe.h"
#include "fpoll_kernel.h"
#include "gemerror.h"
#include "ip_socket.h"
#include "ksched.h"
#include "ksched_sequence.h"
#include "lwip_core.h"
#include "lwip_udp.h"
#include "socket_dispatch.h"
#include "string.h"
#include "unix_socket_abi.h"

typedef struct {
    XFS_FILE file;
    LWIP_UDP_SOCKET *udp;
    ULONG family;
} UDP_FILE;

typedef struct {
    UDP_FILE *file;
    const SOCKET_ENDPOINT *endpoint;
} UDP_WAIT;

static BOOL fd_invalid(const SOCKET_ENDPOINT *endpoint)
{
    return endpoint && socket_endpoint_invalid(endpoint);
}

static BOOL receive_ready(void *argument)
{
    const UDP_WAIT *wait = argument;

    return lwip_core_status() != E_OK || fd_invalid(wait->endpoint) ||
        lwip_udp_scope_lost(wait->file->udp) || lwip_udp_peek(wait->file->udp) ||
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
        if (lwip_core_status() != E_OK || lwip_udp_scope_lost(wait->file->udp))
            return EACCDN;
        if (lwip_udp_peek(wait->file->udp))
            return E_OK;
        if ((flags & PTOS_MSG_DONTWAIT) || (wait->file->file.fp.flags & GEMDOS_O_NDELAY) ||
            !ip_socket_can_wait())
            return EAGAIN;
        status = ksched_wait_signal_observed(receive_ready, wait, &observation);
        if (status != KSCHED_WAIT_READY)
            return status == KSCHED_WAIT_SIGNAL ? EINTR : EACCDN;
    }
}

static LONG receive_datagram(UDP_FILE *file, const SOCKET_ENDPOINT *endpoint, void *kernel,
                             const SOCKET_MESSAGE_ARGS *args, BOOL wide)
{
    UDP_WAIT wait = {file, endpoint};
    IP_SOCKET_IO io = {0};
    LONG rc = ip_socket_prepare_io(&io, args, file->family, LWIP_UDP_PAYLOAD, TRUE, wide, kernel != NULL);

    if (rc == E_OK)
        rc = receive_wait(&wait, args->flags);
    if (rc == E_OK) {
        const LWIP_UDP_RECORD *record = lwip_udp_peek(file->udp);
        ULONG length = io.payload.length;
        ULONG bytes = length < record->length ? length : record->length;

        /* All ranges are pinned. The worker cannot run while this task
         * copies from the ring and commits consumption on the boot CPU. */
        if (bytes && !socket_copy_io(&io.payload, kernel, (UBYTE *)record->data, bytes, TRUE))
            rc = EIMBA;
        if (rc == E_OK)
            rc = ip_socket_finish_receive(&io, file->family, &record->source,
                                          args->flags, bytes < record->length ? PTOS_MSG_TRUNC : 0);
        if (rc == E_OK) {
            rc = args->flags & PTOS_MSG_TRUNC ? record->length : bytes;
            if (!(args->flags & PTOS_MSG_PEEK))
                lwip_udp_pop(file->udp);
        }
    }
    ip_socket_release_io(&io);
    return rc;
}

static LONG send_datagram(UDP_FILE *file, const SOCKET_ENDPOINT *endpoint, const void *kernel,
                          const SOCKET_MESSAGE_ARGS *args, BOOL wide)
{
    IP_SOCKET_IO io = {0};
    IP_SOCKET_NAME dest;
    UBYTE staging[LWIP_UDP_PAYLOAD];
    LONG rc = ip_socket_prepare_io(&io, args, file->family, sizeof(staging), TRUE, wide, kernel != NULL);
    unsigned length = io.payload.length;

    if (rc == E_OK && io.name)
        rc = ip_socket_read_name(file->family, io.name, io.name_length, FALSE, &dest);
    if (rc == E_OK && !kernel && length && !socket_copy_io(&io.payload, NULL, staging, length, FALSE))
        rc = EIMBA;
    ip_socket_release_io(&io);
    if (rc != E_OK)
        return rc;
    if (fd_invalid(endpoint))
        return EIHNDL;
    if (ksched_cancellation_pending())
        return EACCDN;
    return lwip_udp_send(file->udp, io.name ? &dest : NULL, kernel ? kernel : staging, length);
}

static long _cdecl udp_read(FILEPTR *fp, char *buffer, long length)
{
    SOCKET_MESSAGE_ARGS args = {.length = length, .receive = TRUE};

    return length ? receive_datagram((UDP_FILE *)fp, NULL, buffer, &args, FALSE) : E_OK;
}

static long _cdecl udp_write(FILEPTR *fp, const char *buffer, long length)
{
    SOCKET_MESSAGE_ARGS args = {.length = length};

    return send_datagram((UDP_FILE *)fp, NULL, buffer, &args, FALSE);
}

static long _cdecl udp_user_transfer(FILEPTR *fp, BOOL write, ULONG address, LONG length)
{
    SOCKET_MESSAGE_ARGS args = {.buffer = address, .length = length, .receive = !write};

    if (write)
        return send_datagram((UDP_FILE *)fp, NULL, NULL, &args, FALSE);
    return length ? receive_datagram((UDP_FILE *)fp, NULL, NULL, &args, FALSE) : E_OK;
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

    if (lwip_core_status() != E_OK)
        return FS_READY_ERROR | FS_READY_HANGUP;
    if (lwip_udp_scope_lost(file->udp))
        return FS_READY_HANGUP | (lwip_udp_scope_error(file->udp) ? FS_READY_ERROR : 0);
    if (lwip_udp_peek(file->udp))
        ready |= FS_READY_READ;
    return ready & events;
}

static long _cdecl udp_ioctl(FILEPTR *fp, UWORD command, void *value, ULONG size)
{
    const UDP_FILE *file = (const UDP_FILE *)fp;
    LONG *out = value;
    const LWIP_UDP_RECORD *record;

    if (ip_socket_interface_ioctl(command))
        return ip_socket_configure_interface(command, value, size);
#if CONF_WITH_NATIVE_IP
    if (command == PTOS_IP_DHCP4_SOCKET) {
        KPROC_CREDENTIALS credentials;
        PTOS_DHCP4_SOCKET *request = value;

        if (file->family != PTOS_AF_INET)
            return EAFNOSUPPORT;
        if (size != sizeof(*request) || request->size != size ||
            request->version != PTOS_IP_IF_VERSION || (request->flags & ~PTOS_DHCP4_CONFIGURED))
            return EINVAL;
        if (!kproc_credentials(run, &credentials) || credentials.user.effective || !ip_socket_can_wait())
            return EACCDN;
        return lwip_udp_dhcp4_socket(file->udp, request);
    }
#endif
    if (size != sizeof(*out))
        return EINVAL;
    switch (command) {
    case GEMDOS_F_SETFL:
        fp->flags = (fp->flags & ~GEMDOS_O_NDELAY) | (*out & GEMDOS_O_NDELAY);
        fpoll_notify();
        return E_OK;
    case GEMDOS_FIONREAD:
        record = lwip_udp_peek(file->udp);
        *out = record ? record->length : 0;
        return E_OK;
    case GEMDOS_FIONWRITE:
        *out = lwip_udp_scope_lost(file->udp) ? 0 : lwip_udp_options(file->udp)->send_limit;
        return E_OK;
    case GEMDOS_FIOEXCEPT:
        *out = 0;
        return E_OK;
    default:
        return EINVFN;
    }
}

static long _cdecl udp_ioctl_spec(const FILEPTR *fp, UWORD command, XFS_IOCTL_SPEC *spec)
{
#if CONF_WITH_NATIVE_IP
    if (command == PTOS_IP_DHCP4_SOCKET) {
        spec->kind = XFS_IOCTL_INOUT;
        spec->size = sizeof(PTOS_DHCP4_SOCKET);
        return E_OK;
    }
#endif
    return ip_socket_ioctl_spec(fp, command, spec);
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
    if (!ip_socket_can_wait())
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
    IP_SOCKET_NAME name;
    LONG rc;

    if (!ip_socket_can_wait())
        return EAGAIN;
    rc = socket_prepare_address(&output, address, length, ip_socket_address_size(file->family));
    if (rc == E_OK)
        rc = fd_invalid(endpoint) ? EIHNDL : lwip_udp_name(file->udp, peer, &name);
    if (rc == E_OK)
        rc = ip_socket_write_name(file->family, &output, &name);
    socket_release_address(&output);
    return rc;
}

static LONG udp_call(const SOCKET_ENDPOINT *endpoint, const SOCKET_REQUEST *request, PROCESS_FD max_fd)
{
    UDP_FILE *file = (UDP_FILE *)endpoint->file;
    const SOCKET_MESSAGE_ARGS *message = &request->arg.message;
    const SOCKET_OPTION_ARGS *option = &request->arg.option;
    IP_SOCKET_NAME name;
    IP_SOCKET_OPTION kind;
    LONG rc, value;

    switch (request->op) {
    case GEMDOS_FBIND:
    case GEMDOS_FCONNECT:
        if (!ip_socket_can_wait())
            return EAGAIN;
        rc = ip_socket_read_name(file->family, request->arg.name.address, request->arg.name.length,
                       request->op == GEMDOS_FBIND, &name);
        if (rc != E_OK)
            return rc;
        if (fd_invalid(endpoint))
            return EIHNDL;
        if (ksched_cancellation_pending())
            return EACCDN;
        return request->op == GEMDOS_FBIND ? lwip_udp_bind(file->udp, &name) : lwip_udp_connect(file->udp, &name);
    case GEMDOS_FSENDTO: case GEMDOS_FSENDMSG:
        return send_datagram(file, endpoint, NULL, message, max_fd > INT16_MAX);
    case GEMDOS_FRECVFROM: case GEMDOS_FRECVMSG:
        return receive_datagram(file, endpoint, NULL, message, max_fd > INT16_MAX);
    case GEMDOS_FGETSOCKNAME:
    case GEMDOS_FGETPEERNAME:
        return udp_getname(file, endpoint, request->op == GEMDOS_FGETPEERNAME,
                           request->arg.name.address, request->arg.name.length);
    case GEMDOS_FGETSOCKOPT:
        if (option->level != PTOS_SOL_SOCKET)
            return ip_socket_write_option(file->family, FALSE, option, lwip_udp_options(file->udp));
        switch (option->name) {
        case PTOS_SO_TYPE: value = PTOS_SOCK_DGRAM; break;
        case PTOS_SO_ERROR: value = -lwip_udp_scope_error(file->udp); break;
        case PTOS_SO_ACCEPTCONN: value = 0; break;
        default: return ip_socket_write_option(file->family, FALSE, option, lwip_udp_options(file->udp));
        }
        rc = socket_write_option(option->value, option->length, &value, sizeof(value));
        if (rc == E_OK && option->name == PTOS_SO_ERROR && value && value == -lwip_udp_scope_error(file->udp))
            lwip_udp_clear_scope_error(file->udp);
        return rc;
    case GEMDOS_FSETSOCKOPT:
        rc = ip_socket_read_option(file->family, FALSE, option, &kind, &value);
        if (rc != E_OK)
            return rc;
        if (!ip_socket_can_wait())
            return EAGAIN;
        if (fd_invalid(endpoint))
            return EIHNDL;
        if (ksched_cancellation_pending())
            return EACCDN;
        return lwip_udp_set_option(file->udp, kind, value);
    default:
        return EOPNOTSUPP;
    }
}

const SOCKET_BACKEND inet_socket_backend = {PTOS_AF_INET, &udp_device, udp_create, udp_call, PTOS_SOCK_DGRAM};
const SOCKET_BACKEND inet6_socket_backend = {PTOS_AF_INET6, &udp_device, udp_create, udp_call, PTOS_SOCK_DGRAM};
