/* XFS descriptions for isolated TCP streams. GPL version 2 or later. */
#include "emutos.h"
#include "bdosstub.h"
#include "fpipe.h"
#include "fpoll_kernel.h"
#include "gemerror.h"
#include "ip_socket.h"
#include "ksched.h"
#include "ksched_sequence.h"
#include "ksignal.h"
#include "lwip_stream.h"
#include "string.h"
#include "unix_socket_abi.h"

typedef struct {
    XFS_FILE file;
    LWIP_STREAM *stream;
    ULONG family;
} TCP_FILE;

typedef enum { TCP_RECEIVE, TCP_SEND, TCP_ACCEPT, TCP_CONNECT } TCP_WAIT_OP;
typedef struct {
    TCP_FILE *file;
    const SOCKET_ENDPOINT *endpoint;
    TCP_WAIT_OP op;
} TCP_WAIT;

static BOOL fd_invalid(const SOCKET_ENDPOINT *endpoint)
{
    return endpoint && socket_endpoint_invalid(endpoint);
}

static BOOL stream_ready(void *argument)
{
    const TCP_WAIT *wait = argument;
    const LWIP_STREAM_STATUS *status = lwip_stream_status(wait->file->stream);

    if (fd_invalid(wait->endpoint) || (wait->file->file.fp.flags & GEMDOS_O_NDELAY))
        return TRUE;
    switch (wait->op) {
    case TCP_RECEIVE: return status->readable || status->eof || status->state != STREAM_CONNECTED;
    case TCP_SEND: return status->writable || status->write_closed || status->state != STREAM_CONNECTED;
    case TCP_ACCEPT: return status->pending != 0;
    default: return status->state != STREAM_CONNECTING;
    }
}

static LONG wait_stream(TCP_FILE *file, const SOCKET_ENDPOINT *endpoint, TCP_WAIT_OP op, ULONG flags)
{
    TCP_WAIT wait = {file, endpoint, op};
    KSCHED_WAIT_OBSERVATION observation;

    for (;;) {
        KSCHED_WAIT_RESULT result;

        fpoll_observe(&observation);
        if (ksched_cancellation_pending())
            return EACCDN;
        if (fd_invalid(endpoint))
            return EIHNDL;
        if (stream_ready(&wait))
            return E_OK;
        if ((flags & PTOS_MSG_DONTWAIT) || !ip_socket_can_wait())
            return EAGAIN;
        result = ksched_wait_signal_observed(stream_ready, &wait, &observation);
        if (result != KSCHED_WAIT_READY)
            return result == KSCHED_WAIT_SIGNAL ? EINTR : EACCDN;
    }
}

static LONG tcp_receive(TCP_FILE *file, const SOCKET_ENDPOINT *endpoint, void *kernel,
                        ULONG buffer, ULONG length, ULONG flags, ULONG name, ULONG namelen)
{
    const LWIP_STREAM_STATUS *status = lwip_stream_status(file->stream);
    KPROC_USER_COPY copy = {0};
    SOCKET_ADDRESS_OUTPUT output = {0};
    UBYTE staging[LWIP_STREAM_CHUNK];
    LONG rc;

    if (flags & ~(PTOS_MSG_PEEK | PTOS_MSG_DONTWAIT))
        return EOPNOTSUPP;
    if ((LONG)length < 0)
        return EINVAL;
    if (!length)
        return E_OK;
    if (length > sizeof(staging))
        length = sizeof(staging);
    rc = socket_prepare_address(&output, name, namelen, ip_socket_address_size(file->family));
    if (rc == E_OK && !kernel)
        rc = kproc_user_copy_begin(&copy, buffer, length, TRUE);
    if (rc == E_OK)
        rc = wait_stream(file, endpoint, TCP_RECEIVE, flags);
    if (rc == E_OK && (status->state == STREAM_CONNECTED || status->state == STREAM_FAILED)) {
        if (status->readable) {
            unsigned bytes = length < status->readable ? length : status->readable;

            lwip_stream_peek(file->stream, kernel ? kernel : staging, bytes);
            if (!kernel && !kproc_user_copy_range(&copy, 0, staging, bytes))
                rc = EIMBA;
            if (rc == E_OK)
                rc = ip_socket_write_name(file->family, &output, &status->peer);
            if (rc == E_OK) {
                rc = bytes;
                if (!(flags & PTOS_MSG_PEEK))
                    lwip_stream_consume(file->stream, bytes);
            }
        } else if (status->error) {
            rc = status->error;
            lwip_stream_clear_error(file->stream);
        } else {
            rc = status->eof ? E_OK : EAGAIN;
        }
    } else if (rc == E_OK) {
        rc = ENOTCONN;
    }
    kproc_user_copy_end(&copy);
    socket_release_address(&output);
    return rc;
}

static LONG tcp_send(TCP_FILE *file, const SOCKET_ENDPOINT *endpoint, const void *kernel,
                     ULONG buffer, ULONG length, ULONG flags)
{
    const LWIP_STREAM_STATUS *status = lwip_stream_status(file->stream);
    LWIP_STREAM_REQUEST request = {.operation = STREAM_SEND, .stream = file->stream};
    UBYTE staging[LWIP_STREAM_CHUNK];
    LONG rc;

    if (flags & ~(PTOS_MSG_DONTWAIT | PTOS_MSG_NOSIGNAL))
        return EOPNOTSUPP;
    if ((LONG)length < 0)
        return EINVAL;
    if (!length)
        return E_OK;
    if (length > sizeof(staging))
        length = sizeof(staging);
    if (!ip_socket_can_wait())
        return EAGAIN;
    if (!kernel) {
        rc = socket_copy_user(buffer, staging, length, FALSE);
        if (rc < 0)
            return rc;
    }
    request.payload = kernel ? kernel : staging;
    request.count = length;
    for (;;) {
        rc = wait_stream(file, endpoint, TCP_SEND, flags);
        if (rc != E_OK)
            break;
        if (status->write_closed || status->state == STREAM_FAILED) {
            rc = EPIPE;
            break;
        }
        if (status->state != STREAM_CONNECTED) {
            rc = ENOTCONN;
            break;
        }
        rc = lwip_stream_call(&request);
        if (rc != 0)
            break;
        if ((flags & PTOS_MSG_DONTWAIT) || (file->file.fp.flags & GEMDOS_O_NDELAY)) {
            rc = EAGAIN;
            break;
        }
        /* An ACK may have restored writability before this task resumed.
         * Recheck the wait predicate before retrying the TCP write. */
    }
#if CONF_WITH_SIGNALS
    if (rc == EPIPE && !(flags & PTOS_MSG_NOSIGNAL))
        ksignal_pipe();
#endif
    return rc;
}

static long _cdecl tcp_read(FILEPTR *fp, char *buffer, long length)
{
    return tcp_receive((TCP_FILE *)fp, NULL, buffer, 0, length, 0, 0, 0);
}

static long _cdecl tcp_write(FILEPTR *fp, const char *buffer, long length)
{
    return tcp_send((TCP_FILE *)fp, NULL, buffer, 0, length, 0);
}

static long _cdecl tcp_user_transfer(FILEPTR *fp, BOOL write, ULONG address, LONG length)
{
    if (write)
        return tcp_send((TCP_FILE *)fp, NULL, NULL, address, length, 0);
    return tcp_receive((TCP_FILE *)fp, NULL, NULL, address, length, 0, 0, 0);
}

static long _cdecl tcp_seek(FILEPTR *fp, long offset, int whence)
{
    UNUSED(fp);
    UNUSED(offset);
    UNUSED(whence);
    return E_SEEK;
}

static long _cdecl tcp_close_file(FILEPTR *fp, int pid)
{
    TCP_FILE *file = (TCP_FILE *)fp;

    UNUSED(pid);
    if (file->stream)
        lwip_stream_close(file->stream);
    return E_OK;
}

static long _cdecl tcp_ready(const FILEPTR *fp, UWORD events)
{
    const LWIP_STREAM_STATUS *status = lwip_stream_status(((const TCP_FILE *)fp)->stream);
    UWORD ready = 0;

    if (status->readable || status->eof || status->pending)
        ready |= events & FS_READY_READ;
    if (status->writable || status->write_closed || status->state == STREAM_FAILED)
        ready |= events & FS_READY_WRITE;
    if (status->error)
        ready |= FS_READY_ERROR;
    if (status->eof && (status->write_closed || status->state == STREAM_FAILED))
        ready |= FS_READY_HANGUP;
    return ready;
}

static long _cdecl tcp_ioctl_spec(const FILEPTR *fp, UWORD command, XFS_IOCTL_SPEC *spec)
{
    UNUSED(fp);
    switch (command) {
    case GEMDOS_F_SETFL:
        spec->kind = XFS_IOCTL_SCALAR;
        spec->size = 0;
        return E_OK;
    case GEMDOS_FIONREAD: case GEMDOS_FIONWRITE: case GEMDOS_FIOEXCEPT:
        spec->kind = XFS_IOCTL_OUT;
        spec->size = sizeof(LONG);
        return E_OK;
    default: return EINVFN;
    }
}

static long _cdecl tcp_ioctl(FILEPTR *fp, UWORD command, void *value, ULONG size)
{
    const LWIP_STREAM_STATUS *status = lwip_stream_status(((TCP_FILE *)fp)->stream);
    LONG *out = value;

    if (size != sizeof(*out))
        return EINVAL;
    switch (command) {
    case GEMDOS_F_SETFL:
        fp->flags = (fp->flags & ~GEMDOS_O_NDELAY) | (*out & GEMDOS_O_NDELAY);
        fpoll_notify();
        return E_OK;
    case GEMDOS_FIONREAD: *out = status->readable; return E_OK;
    case GEMDOS_FIONWRITE: *out = status->writable; return E_OK;
    case GEMDOS_FIOEXCEPT: *out = 0; return E_OK;
    default: return EINVFN;
    }
}

static const DEVDRV tcp_device = {
    .read = tcp_read,
    .write = tcp_write,
    .lseek = tcp_seek,
    .close = tcp_close_file
};

static const struct ptos_xfs_extensions tcp_extensions = {
    .version = PTOS_XFS_EXT_VERSION,
    .size = sizeof(tcp_extensions),
    .ready = tcp_ready,
    .ioctl_spec = tcp_ioctl_spec,
    .ioctl = tcp_ioctl,
    .flags = PTOS_XFS_STREAM_IO | PTOS_XFS_CONCURRENT_IO,
    .user_transfer = tcp_user_transfer,
    .device_mode = XFS_IFSOCK | 0600
};

static TCP_FILE *allocate_file(ULONG family)
{
    TCP_FILE *file = ptos_xfs_alloc(sizeof(*file));

    if (file) {
        memset(file, 0, sizeof(*file));
        file->family = family;
        file->file.fp.links = 1;
        file->file.fp.flags = RW_MODE;
        file->file.fp.dev = (DEVDRV *)&tcp_device;
        file->file.extensions = &tcp_extensions;
    }
    return file;
}

static LONG tcp_create(ULONG family, ULONG type, ULONG protocol, BOOL pair, ULONG output, PROCESS_FD max_fd)
{
    LWIP_STREAM_REQUEST request = {.operation = STREAM_OPEN, .family = family};
    KSCHED_CLEANUP_SCOPE cleanup = {0};
    TCP_FILE *file;
    LONG rc;

    UNUSED(type);
    UNUSED(output);
    if (pair)
        return EOPNOTSUPP;
    if (protocol && protocol != PTOS_IPPROTO_TCP)
        return EPROTONOSUPPORT;
    if (!ip_socket_can_wait())
        return EAGAIN;
    if (ksched_cancellation_pending())
        return EACCDN;
    file = allocate_file(family);
    if (!file)
        return ENSMEM;
    ksched_cleanup_begin(&cleanup);
    rc = lwip_stream_call(&request);
    if (rc == E_OK) {
        file->stream = request.stream;
        rc = xfs_publish_file(&file->file, FALSE, GEMDOS_FD_CLOEXEC, max_fd);
    }
    if (rc < 0)
        xfs_close_file(&file->file);
    ksched_cleanup_end(&cleanup);
    return rc;
}

static LONG tcp_accept_file(TCP_FILE *listener, const SOCKET_ENDPOINT *endpoint,
                            ULONG address, ULONG length, PROCESS_FD max_fd)
{
    SOCKET_ADDRESS_OUTPUT output = {0};
    LWIP_STREAM *pending = NULL;
    TCP_FILE *child;
    LONG rc;

    if (lwip_stream_status(listener->stream)->state != STREAM_LISTENING)
        return EINVAL;
    rc = socket_prepare_address(&output, address, length, ip_socket_address_size(listener->family));
    if (rc == E_OK)
        rc = wait_stream(listener, endpoint, TCP_ACCEPT, 0);
    if (rc == E_OK) {
        pending = lwip_stream_pending(listener->stream);
        if (pending)
            rc = ip_socket_write_name(listener->family, &output, &lwip_stream_status(pending)->peer);
        else
            rc = EAGAIN;
    }
    if (rc == E_OK) {
        child = allocate_file(listener->family);
        if (!child) {
            rc = ENSMEM;
        } else {
            child->stream = pending;
            rc = xfs_publish_file(&child->file, FALSE, GEMDOS_FD_CLOEXEC, max_fd);
            if (rc >= 0) {
                lwip_stream_accepted(listener->stream);
            } else {
                child->stream = NULL;
                xfs_close_file(&child->file);
            }
        }
    }
    socket_release_address(&output);
    return rc;
}

static LONG tcp_connect_file(TCP_FILE *file, const SOCKET_ENDPOINT *endpoint, LWIP_STREAM_REQUEST *request)
{
    const LWIP_STREAM_STATUS *status = lwip_stream_status(file->stream);
    LONG rc = lwip_stream_call(request);

    if (rc == E_OK && status->state == STREAM_CONNECTING)
        rc = wait_stream(file, endpoint, TCP_CONNECT, 0);
    if (rc == E_OK) {
        if (status->state == STREAM_CONNECTING)
            return EINPROGRESS;
        if (status->state != STREAM_CONNECTED) {
            rc = status->error ? status->error : ENOTCONN;
            lwip_stream_clear_error(file->stream);
        }
    }
    return rc;
}

static LONG tcp_call(const SOCKET_ENDPOINT *endpoint, const SOCKET_REQUEST *call, PROCESS_FD max_fd)
{
    TCP_FILE *file = (TCP_FILE *)endpoint->file;
    const LWIP_STREAM_STATUS *status = lwip_stream_status(file->stream);
    const SOCKET_MESSAGE_ARGS *message = &call->arg.message;
    const SOCKET_OPTION_ARGS *option = &call->arg.option;
    LWIP_STREAM_REQUEST request = {.stream = file->stream};
    SOCKET_ADDRESS_OUTPUT output = {0};
    LONG rc, value;

    switch (call->op) {
    case GEMDOS_FBIND:
    case GEMDOS_FCONNECT:
        request.operation = call->op == GEMDOS_FBIND ? STREAM_BIND : STREAM_CONNECT;
        rc = ip_socket_read_name(file->family, call->arg.name.address, call->arg.name.length,
                                 request.operation == STREAM_BIND, &request.name);
        if (rc != E_OK)
            return rc;
        break;
    case GEMDOS_FLISTEN: case GEMDOS_FSHUTDOWN:
        request.operation = call->op == GEMDOS_FLISTEN ? STREAM_LISTEN : STREAM_SHUTDOWN;
        request.count = call->arg.value;
        break;
    case GEMDOS_FACCEPT:
        return tcp_accept_file(file, endpoint, call->arg.name.address, call->arg.name.length, max_fd);
    case GEMDOS_FSENDTO:
        if (message->name || message->name_length)
            return EISCONN;
        return tcp_send(file, endpoint, NULL, message->buffer, message->length, message->flags);
    case GEMDOS_FRECVFROM:
        return tcp_receive(file, endpoint, NULL, message->buffer, message->length,
                           message->flags, message->name, message->name_length);
    case GEMDOS_FGETSOCKNAME:
    case GEMDOS_FGETPEERNAME:
        rc = socket_prepare_address(&output, call->arg.name.address, call->arg.name.length,
                                    ip_socket_address_size(file->family));
        if (rc == E_OK) {
            if (fd_invalid(endpoint))
                rc = EIHNDL;
            else if (call->op == GEMDOS_FGETPEERNAME && status->state != STREAM_CONNECTED)
                rc = ENOTCONN;
            else
                rc = ip_socket_write_name(file->family, &output,
                    call->op == GEMDOS_FGETPEERNAME ? &status->peer : &status->local);
        }
        socket_release_address(&output);
        return rc;
    case GEMDOS_FGETSOCKOPT:
        if (option->level != PTOS_SOL_SOCKET)
            return ENOPROTOOPT;
        switch (option->name) {
        case PTOS_SO_TYPE: value = PTOS_SOCK_STREAM; break;
        case PTOS_SO_ACCEPTCONN: value = status->state == STREAM_LISTENING; break;
        case PTOS_SO_ERROR: value = -status->error; break;
        default: return ENOPROTOOPT;
        }
        rc = socket_write_option(option->value, option->length, &value, sizeof(value));
        if (rc == E_OK && option->name == PTOS_SO_ERROR && value && value == -status->error)
            lwip_stream_clear_error(file->stream);
        return rc;
    case GEMDOS_FSETSOCKOPT: return ENOPROTOOPT;
    default: return EOPNOTSUPP;
    }
    if (!ip_socket_can_wait())
        return EAGAIN;
    if (fd_invalid(endpoint))
        return EIHNDL;
    if (ksched_cancellation_pending())
        return EACCDN;
    return request.operation == STREAM_CONNECT ? tcp_connect_file(file, endpoint, &request) : lwip_stream_call(&request);
}

const SOCKET_BACKEND inet_tcp_socket_backend = {PTOS_AF_INET, &tcp_device, tcp_create, tcp_call, PTOS_SOCK_STREAM};
const SOCKET_BACKEND inet6_tcp_socket_backend = {PTOS_AF_INET6, &tcp_device, tcp_create, tcp_call, PTOS_SOCK_STREAM};
