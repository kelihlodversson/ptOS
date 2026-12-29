/* Internal contract between GEMDOS socket dispatch and protocol backends.
 * GPL version 2 or later. See doc/license.txt. */
#ifndef PTOS_SOCKET_DISPATCH_H
#define PTOS_SOCKET_DISPATCH_H

#include "fs.h"
#include "kproc.h"
#include "socket_abi.h"
#include "xfs.h"

typedef struct {
    XFS_FILE *file;
    PD *owner;
    PROCESS_FD fd;
    UQUAD generation;
} SOCKET_ENDPOINT;

typedef struct {
    ULONG buffer; /* Data buffer or six-field message header with vector I/O. */
    ULONG length, flags;
    ULONG name, name_length; /* Length pointer for recvfrom, value for sendto. */
    BOOL vector, receive;
} SOCKET_MESSAGE_ARGS;

typedef struct {
    ULONG level, name, value, length; /* Length pointer on get. */
} SOCKET_OPTION_ARGS;

typedef struct {
    WORD op;
    union {
        struct {
            ULONG address, length; /* Length pointer on accept/getname. */
        } name;
        SOCKET_MESSAGE_ARGS message;
        SOCKET_OPTION_ARGS option;
        LONG value; /* Backlog or shutdown mode. */
    } arg;
} SOCKET_REQUEST;

typedef struct {
    ULONG family;
    const DEVDRV *device;
    LONG (*create)(ULONG family, ULONG type, ULONG protocol, BOOL pair, ULONG output,
                   PROCESS_FD max_fd);
    /* The dispatcher retains the description until the callback returns.
     * A backend that can wait must recheck the descriptor binding. */
    LONG (*call)(const SOCKET_ENDPOINT *endpoint, const SOCKET_REQUEST *request,
                 PROCESS_FD max_fd);
    ULONG type; /* Zero lets the backend handle all types for its family. */
} SOCKET_BACKEND;

LONG socket_dispatch(WORD fn, const ULONG args[6], PROCESS_FD max_fd);
BOOL socket_endpoint_invalid(const SOCKET_ENDPOINT *endpoint);

typedef struct {
    KPROC_USER_COPY *copies;
    const PTOS_SOCKET_IOV *iov;
    unsigned count, length, prepared;
} SOCKET_IO;

typedef struct {
    KPROC_USER_COPY name, size;
    ULONG capacity;
} SOCKET_ADDRESS_OUTPUT;

LONG socket_copy_user(ULONG address, void *data, ULONG bytes, BOOL write);
LONG socket_measure_io(SOCKET_IO *io, unsigned limit, BOOL require_full);
LONG socket_prepare_io(SOCKET_IO *io, BOOL write);
BOOL socket_copy_io(SOCKET_IO *io, void *kernel, UBYTE *data, unsigned length, BOOL receive);
void socket_release_io(SOCKET_IO *io);
LONG socket_prepare_address(SOCKET_ADDRESS_OUTPUT *out, ULONG address, ULONG size, ULONG limit);
LONG socket_write_address(SOCKET_ADDRESS_OUTPUT *out, const void *name, LONG size);
void socket_release_address(SOCKET_ADDRESS_OUTPUT *out);
LONG socket_write_option(ULONG address, ULONG size_address, const void *data, LONG length);

#endif
