/* Kernel staging contract for isolated TCP streams. GPL version 2 or later. */
#ifndef PTOS_LWIP_STREAM_H
#define PTOS_LWIP_STREAM_H

#include "ip_socket_name.h"
#include "ip_socket_options.h"

#define LWIP_STREAM_CHUNK 512

typedef struct lwip_stream LWIP_STREAM;
typedef enum {
    STREAM_NEW, STREAM_CONNECTING, STREAM_CONNECTED, STREAM_LISTENING, STREAM_FAILED
} LWIP_STREAM_STATE;

typedef struct {
    LWIP_STREAM_STATE state;
    unsigned readable, writable, pending;
    BOOL eof, write_closed;
    LONG error;
    IP_SOCKET_NAME local, peer;
    IP_SOCKET_OPTIONS options;
} LWIP_STREAM_STATUS;

typedef enum {
    STREAM_OPEN, STREAM_BIND, STREAM_CONNECT, STREAM_LISTEN, STREAM_SEND, STREAM_SHUTDOWN, STREAM_SET_OPTION
} LWIP_STREAM_OPERATION;

typedef struct {
    LWIP_STREAM_OPERATION operation;
    LWIP_STREAM *stream;
    ULONG family;
    IP_SOCKET_NAME name;
    const void *payload;
    LONG count; /* Send length, listen backlog, shutdown mode, or option value. */
    IP_SOCKET_OPTION option;
} LWIP_STREAM_REQUEST;

/* STREAM_SEND with a positive count returns bytes queued. Zero means TCP
 * made no progress. EAGAIN means the command queue could not admit it. */
LONG lwip_stream_call(LWIP_STREAM_REQUEST *request);
void lwip_stream_close(LWIP_STREAM *stream);
void lwip_stream_service(void);
#if CONF_WITH_NATIVE_IP
void lwip_stream_retire_scope(unsigned zone);
#endif
/* Snapshot, data and accept queue operations do not yield on the boot CPU. */
const LWIP_STREAM_STATUS *lwip_stream_status(const LWIP_STREAM *stream);
void lwip_stream_clear_error(LWIP_STREAM *stream);
void lwip_stream_peek(const LWIP_STREAM *stream, void *data, unsigned length);
void lwip_stream_consume(LWIP_STREAM *stream, unsigned length);
LWIP_STREAM *lwip_stream_pending(const LWIP_STREAM *listener);
void lwip_stream_accepted(LWIP_STREAM *listener);

#endif
