/* Common GEMDOS socket dispatch on PROCESS and XFS descriptions.
 * GPL version 2 or later. See doc/license.txt. */
#include "emutos.h"
#include "bdosstub.h"
#include "gemerror.h"
#include "kheap.h"
#include "process_files.h"
#include "socket_dispatch.h"
#include "string.h"

extern const SOCKET_BACKEND unix_socket_backend;
#if CONF_WITH_LWIP_LOOPBACK_TEST
extern const SOCKET_BACKEND inet_socket_backend;
extern const SOCKET_BACKEND inet6_socket_backend;
extern const SOCKET_BACKEND inet_tcp_socket_backend;
extern const SOCKET_BACKEND inet6_tcp_socket_backend;
#endif

/* Register protocol families here. Only creation selects by address family;
 * operations on open sockets select by the trusted XFS device driver. */
static const SOCKET_BACKEND *const socket_backends[] = {
    &unix_socket_backend,
#if CONF_WITH_LWIP_LOOPBACK_TEST
    &inet_socket_backend, &inet6_socket_backend,
    &inet_tcp_socket_backend, &inet6_tcp_socket_backend,
#endif
};

static void socket_decode_request(SOCKET_REQUEST *request, WORD fn, const ULONG args[6])
{
    request->op = fn;
    switch (fn) {
    case GEMDOS_FBIND:
    case GEMDOS_FCONNECT:
    case GEMDOS_FACCEPT:
    case GEMDOS_FGETPEERNAME:
    case GEMDOS_FGETSOCKNAME:
        request->arg.name.address = args[1];
        request->arg.name.length = args[2];
        break;
    case GEMDOS_FRECVMSG:
    case GEMDOS_FSENDMSG:
        request->arg.message = (SOCKET_MESSAGE_ARGS){
            .buffer = args[1], .flags = args[2],
            .vector = TRUE, .receive = fn == GEMDOS_FRECVMSG
        };
        break;
    case GEMDOS_FRECVFROM:
    case GEMDOS_FSENDTO:
        request->arg.message = (SOCKET_MESSAGE_ARGS){
            .buffer = args[1], .length = args[2], .flags = args[3],
            .name = args[4], .name_length = args[5], .receive = fn == GEMDOS_FRECVFROM
        };
        break;
    case GEMDOS_FGETSOCKOPT:
    case GEMDOS_FSETSOCKOPT:
        request->arg.option = (SOCKET_OPTION_ARGS){ args[1], args[2], args[3], args[4] };
        break;
    case GEMDOS_FLISTEN:
    case GEMDOS_FSHUTDOWN:
        request->arg.value = (LONG)args[1];
        break;
    }
}

LONG socket_dispatch(WORD fn, const ULONG args[6], PROCESS_FD max_fd)
{
    FS_FILE_REFERENCE pin = FS_FILE_REFERENCE_INIT;
    KSCHED_CLEANUP_SCOPE cleanup = {0};
    SOCKET_ENDPOINT endpoint;
    SOCKET_REQUEST request;
    FS_HANDLE handle;
    LONG rc;
    unsigned i;

    if (!process_files_managed(run))
        return EACCDN;
    if (fn == GEMDOS_FSOCKET || fn == GEMDOS_FSOCKETPAIR) {
        rc = EAFNOSUPPORT;
        for (i = 0; i < ARRAY_SIZE(socket_backends); i++) {
            const SOCKET_BACKEND *backend = socket_backends[i];

            if (backend->family != args[0])
                continue;
            if (!backend->type || backend->type == args[1])
                return backend->create(args[0], args[1], args[2], fn == GEMDOS_FSOCKETPAIR, args[3], max_fd);
            rc = fn == GEMDOS_FSOCKETPAIR ? EOPNOTSUPP : ESOCKTNOSUPPORT;
        }
        return rc;
    }

    endpoint.owner = run;
    endpoint.fd = (LONG)args[0];
    if (endpoint.fd > max_fd)
        return EIHNDL;
    rc = fs_handle_lookup(endpoint.fd, &handle);
    if (rc < 0)
        return rc;
    if (handle.bios || !handle.slot->f_xfs)
        return ENOTSOCK;

    /* Device lookup and pinning have no scheduling point. The pin retains
     * that exact XFS description across blocking operations in the backend. */
    for (i = 0; i < ARRAY_SIZE(socket_backends); i++)
        if (handle.slot->f_xfs->fp.dev == socket_backends[i]->device)
            break;
    if (i == ARRAY_SIZE(socket_backends))
        return ENOTSOCK;

    rc = fs_reference_pin(&handle, &pin);
    if (rc < 0)
        return rc;
    ksched_cleanup_begin(&cleanup);
    endpoint.file = pin.owner->f_xfs;
    endpoint.generation = process_files_binding_generation(endpoint.owner, endpoint.fd);
    socket_decode_request(&request, fn, args);
    rc = socket_backends[i]->call(&endpoint, &request, max_fd);
    fs_reference_unpin(&pin);
    ksched_cleanup_end(&cleanup);
    return rc;
}

BOOL socket_endpoint_invalid(const SOCKET_ENDPOINT *endpoint)
{
    return endpoint->generation &&
        process_files_binding_generation(endpoint->owner, endpoint->fd) != endpoint->generation;
}

static unsigned minimum(unsigned a, unsigned b)
{
    return a < b ? a : b;
}

LONG socket_copy_user(ULONG address, void *data, ULONG bytes, BOOL write)
{
    KPROC_USER_COPY copy = {0};
    LONG rc = kproc_user_copy_begin(&copy, address, bytes, write);

    if (rc == E_OK && !kproc_user_copy_range(&copy, 0, data, bytes))
        rc = EIMBA;
    kproc_user_copy_end(&copy);
    return rc;
}

LONG socket_measure_io(SOCKET_IO *io, unsigned limit, BOOL require_full)
{
    unsigned i;

    io->length = 0;
    for (i = 0; i < io->count; i++) {
        LONG length = io->iov[i].len;

        if (length < 0)
            return EINVAL;
        if (require_full && length > limit - io->length)
            return EMSGSIZE;
        io->length += minimum(length, limit - io->length);
    }
    return E_OK;
}

/* All ranges used by one delivery are made resident before queue inspection.
 * The pinned pages can be copied without invoking a pager or yielding. */
LONG socket_prepare_io(SOCKET_IO *io, BOOL write)
{
    unsigned i, remaining = io->length;

    if (!remaining)
        return E_OK;
    io->copies = kalloc(io->count * sizeof(*io->copies));
    if (!io->copies)
        return ENSMEM;
    memset(io->copies, 0, io->count * sizeof(*io->copies));
    for (i = 0; remaining && i < io->count; i++) {
        unsigned len = minimum(remaining, io->iov[i].len);
        LONG rc;

        if (!len)
            continue;
        io->prepared = i + 1;
        rc = kproc_user_copy_begin(&io->copies[i], io->iov[i].base, len, write);
        if (rc < 0)
            return rc;
        remaining -= len;
    }
    return E_OK;
}

void socket_release_io(SOCKET_IO *io)
{
    while (io->prepared)
        kproc_user_copy_end(&io->copies[--io->prepared]);
    if (io->copies)
        kfree(io->copies);
}

BOOL socket_copy_io(SOCKET_IO *io, void *kernel, UBYTE *data, unsigned length, BOOL receive)
{
    unsigned i;

    if (kernel) {
        if (receive)
            memcpy(kernel, data, length);
        else
            memcpy(data, kernel, length);
        return TRUE;
    }
    for (i = 0; length && i < io->prepared; i++) {
        unsigned len = minimum(length, io->copies[i].bytes);

        if (len && !kproc_user_copy_range(&io->copies[i], 0, data, len))
            return FALSE;
        length -= len;
        data += len;
    }
    return length == 0;
}

LONG socket_prepare_address(SOCKET_ADDRESS_OUTPUT *out, ULONG address, ULONG size, ULONG limit)
{
    LONG rc;

    if (!address)
        return E_OK;
    rc = kproc_user_copy_begin(&out->size, size, sizeof(LONG), TRUE);
    if (rc == E_OK)
        rc = socket_copy_user(size, &out->capacity, sizeof(LONG), FALSE);
    if (rc == E_OK && (LONG)out->capacity < 0)
        rc = EINVAL;
    if (rc == E_OK && out->capacity)
        rc = kproc_user_copy_begin(&out->name, address,
                                   minimum(out->capacity, limit), TRUE);
    return rc;
}

LONG socket_write_address(SOCKET_ADDRESS_OUTPUT *out, const void *name, LONG size)
{
    ULONG copied;

    if (!out->size.active)
        return E_OK;
    copied = minimum(size, out->capacity);
    if (copied && !kproc_user_copy_range(&out->name, 0, (void *)name, copied))
        return EIMBA;
    return kproc_user_copy_write(&out->size, &size) ? E_OK : EIMBA;
}

void socket_release_address(SOCKET_ADDRESS_OUTPUT *out)
{
    kproc_user_copy_end(&out->name);
    kproc_user_copy_end(&out->size);
}

LONG socket_write_option(ULONG address, ULONG size_address, const void *data, LONG length)
{
    KPROC_USER_COPY output = {0}, size = {0};
    LONG capacity, rc;

    rc = socket_copy_user(size_address, &capacity, sizeof(capacity), FALSE);
    if (rc < 0)
        return rc;
    if (capacity < length)
        return EINVAL;
    rc = kproc_user_copy_begin(&size, size_address, sizeof(length), TRUE);
    if (rc == E_OK)
        rc = kproc_user_copy_begin(&output, address, length, TRUE);
    if (rc == E_OK && (!kproc_user_copy_write(&output, data) ||
                       !kproc_user_copy_write(&size, &length)))
        rc = EIMBA;
    kproc_user_copy_end(&output);
    kproc_user_copy_end(&size);
    return rc;
}
