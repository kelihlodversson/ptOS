/* Native TCP on the scheduler root. GPL version 2 or later. */
#include "emutos.h"
#include "fpoll_kernel.h"
#include "gemerror.h"
#include "lwip_address.h"
#include "lwip_commands.h"
#include "lwip_core.h"
#include "lwip_probe.h"
#include "lwip_random.h"
#include "lwip_stream.h"
#include "lwip/ip.h"
#include "lwip/memp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/stats.h"
#include "lwip/sys.h"
#include "lwip/tcp.h"

#define STREAM_LIMIT 8
#define ACCEPT_LIMIT 2
#define FIN_RETRY_MS 1000U

struct lwip_stream {
    struct tcp_pcb *pcb;
    LWIP_STREAM_STATUS status;
    ULONG family;
    BOOL allocated, read_closed;
    enum { STREAM_LIVE, STREAM_RETIRING, STREAM_FIN_PENDING } retirement;
    u32_t close_started;
    unsigned head, credit, backlog;
    LWIP_STREAM *pending[ACCEPT_LIMIT];
    UBYTE receive[TCP_WND];
};

static LWIP_STREAM streams[STREAM_LIMIT];
static u8_t stream_ext_id = LWIP_TCP_PCB_NUM_EXT_ARG_ID_INVALID;

static LONG stream_error(err_t error)
{
    switch (error) {
    case ERR_OK: return E_OK;
    case ERR_MEM: case ERR_BUF: return EAGAIN;
    case ERR_USE: return EADDRINUSE;
    case ERR_RTE: return EACCDN;
    case ERR_CONN: case ERR_CLSD: return ENOTCONN;
    case ERR_VAL: case ERR_ARG: return EINVAL;
    case ERR_TIMEOUT: return ETIMEDOUT;
    default: return EGENRL;
    }
}

static LWIP_STREAM *allocate_stream(void)
{
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(streams); i++) {
        if (!streams[i].allocated) {
            memset(&streams[i], 0, sizeof(streams[i]));
            streams[i].allocated = TRUE;
            return &streams[i];
        }
    }
    return NULL;
}

static void stream_pcb_destroyed(u8_t id, void *data)
{
    LWIP_STREAM *stream = data;

    UNUSED(id);
    if (!stream)
        return;
    stream->pcb = NULL;
    if (stream->retirement != STREAM_LIVE)
        return;
    stream->status.writable = 0;
    stream->status.write_closed = TRUE;
    stream->status.eof = TRUE;
    fpoll_notify();
}

static const struct tcp_ext_arg_callbacks stream_ext = { .destroy = stream_pcb_destroyed };

static void stream_failed(void *data, err_t error)
{
    LWIP_STREAM *stream = data;
    BOOL connecting = stream->status.state == STREAM_CONNECTING;

    stream->pcb = NULL;
    stream->status.writable = 0;
    stream->status.eof = TRUE;
    if (error != ERR_CLSD) {
        stream->status.error = connecting ? (error == ERR_RST ? ECONNREFUSED : ETIMEDOUT) : ECONNRESET;
        stream->status.state = STREAM_FAILED;
    }
    fpoll_notify();
}

static void publish_send_space(LWIP_STREAM *stream, struct tcp_pcb *pcb)
{
    unsigned writable = 0;

    if (stream->status.state == STREAM_CONNECTED && !stream->status.write_closed) {
        unsigned queued = TCP_SND_BUF - tcp_sndbuf(pcb);

        if (queued < stream->status.options.send_limit)
            writable = stream->status.options.send_limit - queued;
    }

    if (writable != stream->status.writable) {
        stream->status.writable = writable;
        fpoll_notify();
    }
}

static err_t stream_sent(void *data, struct tcp_pcb *pcb, u16_t length)
{
    UNUSED(length);
    publish_send_space(data, pcb);
    return ERR_OK;
}

static err_t stream_poll(void *data, struct tcp_pcb *pcb)
{
    publish_send_space(data, pcb);
    return ERR_OK;
}

static err_t stream_recv(void *data, struct tcp_pcb *pcb, struct pbuf *p, err_t error)
{
    LWIP_STREAM *stream = data;
    unsigned tail, first, length;

    if (error != ERR_OK)
        return error;
    if (!p) {
        stream->status.eof = TRUE;
        fpoll_notify();
        return ERR_OK;
    }
    length = p->tot_len;
    if (stream->read_closed) {
        tcp_recved(pcb, length);
    } else {
        unsigned capacity = stream->status.options.receive_limit;

        if (length > capacity || stream->status.readable > capacity - length)
            return ERR_MEM;
        tail = (stream->head + stream->status.readable) % sizeof(stream->receive);
        first = LWIP_MIN(length, sizeof(stream->receive) - tail);
        pbuf_copy_partial(p, stream->receive + tail, first, 0);
        if (first < length)
            pbuf_copy_partial(p, stream->receive, length - first, first);
        stream->status.readable += length;
        fpoll_notify();
    }
    pbuf_free(p);
    return ERR_OK;
}

static void track_pcb(LWIP_STREAM *stream, struct tcp_pcb *pcb)
{
    if (stream_ext_id == LWIP_TCP_PCB_NUM_EXT_ARG_ID_INVALID) {
        stream_ext_id = tcp_ext_arg_alloc_id();
        LWIP_ASSERT("TCP stream extension id", stream_ext_id != LWIP_TCP_PCB_NUM_EXT_ARG_ID_INVALID);
    }
    tcp_ext_arg_set(pcb, stream_ext_id, stream);
    tcp_ext_arg_set_callbacks(pcb, stream_ext_id, &stream_ext);
}

static void apply_tcp_options(const IP_SOCKET_OPTIONS *options, struct tcp_pcb *pcb)
{
    if (options->reuseaddr)
        ip_set_option(pcb, SOF_REUSEADDR);
    else
        ip_reset_option(pcb, SOF_REUSEADDR);
    if (options->keepalive)
        ip_set_option(pcb, SOF_KEEPALIVE);
    else
        ip_reset_option(pcb, SOF_KEEPALIVE);
    if (pcb->state != LISTEN) {
        if (options->nodelay)
            tcp_nagle_disable(pcb);
        else
            tcp_nagle_enable(pcb);
    }
}

static void attach_stream(LWIP_STREAM *stream, struct tcp_pcb *pcb)
{
    apply_tcp_options(&stream->status.options, pcb);
    track_pcb(stream, pcb);
    tcp_arg(pcb, stream);
    tcp_err(pcb, stream_failed);
    tcp_recv(pcb, stream_recv);
    tcp_sent(pcb, stream_sent);
    tcp_poll(pcb, stream_poll, 1);
}

static err_t stream_connected(void *data, struct tcp_pcb *pcb, err_t error)
{
    LWIP_STREAM *stream = data;

    if (error != ERR_OK)
        return error;
    lwip_pack_name(&stream->status.local, stream->family, &pcb->local_ip, pcb->local_port);
    lwip_pack_name(&stream->status.peer, stream->family, &pcb->remote_ip, pcb->remote_port);
    stream->status.state = STREAM_CONNECTED;
    publish_send_space(stream, pcb);
    return ERR_OK;
}

static err_t stream_accept(void *data, struct tcp_pcb *pcb, err_t error)
{
    LWIP_STREAM *listener = data;
    LWIP_STREAM *child;

    if (error != ERR_OK)
        return error;
    if (listener->retirement != STREAM_LIVE || listener->status.pending >= listener->backlog)
        return ERR_MEM;
    child = allocate_stream();
    if (!child)
        return ERR_MEM;
    child->pcb = pcb;
    child->family = listener->family;
    child->status.options = listener->status.options;
    attach_stream(child, pcb);
    listener->pending[listener->status.pending++] = child;
    return stream_connected(child, pcb, ERR_OK);
}

static BOOL fin_pending(const struct tcp_pcb *pcb)
{
    return pcb && (pcb->flags & (TF_CLOSEPEND | TF_FIN)) == TF_CLOSEPEND;
}

static void release_stream(LWIP_STREAM *stream)
{
    if (stream->pcb)
        tcp_ext_arg_set(stream->pcb, stream_ext_id, NULL);
    stream->pcb = NULL;
    stream->allocated = FALSE;
}

static void close_stream(LWIP_STREAM *stream, u32_t now)
{
    struct tcp_pcb *pcb = stream->pcb;

    stream->retirement = STREAM_RETIRING;
    if (pcb) {
        /* tcp_close can destroy the PCB synchronously. Keep the lifetime
         * observer attached after detaching the socket's I/O callbacks. */
        track_pcb(stream, pcb);
        tcp_arg(pcb, NULL);
        if (pcb->state == LISTEN) {
            tcp_accept(pcb, NULL);
            if (tcp_close(pcb) != ERR_OK)
                panic("lwIP: close TCP listener");
        } else {
            tcp_err(pcb, NULL);
            tcp_recv(pcb, NULL);
            tcp_sent(pcb, NULL);
            tcp_poll(pcb, NULL, 0);
            if (tcp_close(pcb) != ERR_OK)
                tcp_abort(pcb);
        }
        /* lwIP reports deferred FIN allocation as ERR_OK. Its timer
         * retries while the worker keeps this stream slot reserved. */
        if (fin_pending(stream->pcb)) {
            stream->retirement = STREAM_FIN_PENDING;
            stream->close_started = now;
            return;
        }
    }
    release_stream(stream);
}

static void return_receive_credit(LWIP_STREAM *stream)
{
    if (stream->pcb && stream->pcb->state != TIME_WAIT && stream->credit)
        tcp_recved(stream->pcb, stream->credit);
    stream->credit = 0;
}

static void service_stream(LWIP_STREAM *stream, u32_t now)
{
    if (!stream->allocated)
        return;
    if (stream->retirement == STREAM_FIN_PENDING) {
        if (fin_pending(stream->pcb)) {
            if (now - stream->close_started < FIN_RETRY_MS)
                return;
            tcp_abort(stream->pcb);
        }
        release_stream(stream);
        return;
    }
    return_receive_credit(stream);
    if (stream->retirement == STREAM_RETIRING) {
        while (stream->status.pending)
            close_stream(stream->pending[--stream->status.pending], now);
        close_stream(stream, now);
    }
}

void lwip_stream_service(void)
{
    u32_t now = sys_now();
    unsigned i;

    ptos_lwip_assert_core();
    for (i = 0; i < ARRAY_SIZE(streams); i++)
        service_stream(&streams[i], now);
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
void lwip_probe_tcp_retirement(struct tcp_pcb *retry, struct tcp_pcb *expire)
{
    const u32_t start = UINT32_MAX - FIN_RETRY_MS / 2;
    void *held[MEMP_NUM_TCP_SEG];
    LWIP_STREAM *recovering, *expiring;
    unsigned count = 0;
    unsigned pcbs;

    ptos_lwip_assert_core();
    recovering = allocate_stream();
    expiring = allocate_stream();
    LWIP_ASSERT("allocate streams for FIN retirement", recovering && expiring);
    recovering->pcb = retry;
    expiring->pcb = expire;
    /* No application data is queued on either PCB, so FIN needs its own
     * segment. Exhaust the actual segment pool before the worker closes. */
    while (count < ARRAY_SIZE(held)) {
        void *segment = memp_malloc(MEMP_TCP_SEG);

        if (!segment)
            break;
        held[count++] = segment;
    }
    LWIP_ASSERT("reserve TCP segments for FIN exhaustion", count);
    lwip_stream_close(recovering);
    lwip_stream_close(expiring);
    service_stream(recovering, start);
    service_stream(expiring, start);
    LWIP_ASSERT("FIN allocation failure retains the PCB and stream slot",
                recovering->allocated && recovering->retirement == STREAM_FIN_PENDING &&
                fin_pending(recovering->pcb) && expiring->allocated &&
                expiring->retirement == STREAM_FIN_PENDING && fin_pending(expiring->pcb));

    tcp_fasttmr();
    service_stream(expiring, start + FIN_RETRY_MS - 1);
    LWIP_ASSERT("FIN retry stays pending under pressure", expiring->allocated && fin_pending(expiring->pcb));
    pcbs = MEMP_STATS_GET(used, MEMP_TCP_PCB);
    service_stream(expiring, start + FIN_RETRY_MS);
    LWIP_ASSERT("FIN deadline frees the PCB and retires the stream", !expiring->allocated &&
                !expiring->pcb && MEMP_STATS_GET(used, MEMP_TCP_PCB) + 1 == pcbs);
    while (count)
        memp_free(MEMP_TCP_SEG, held[--count]);

    tcp_fasttmr();
    LWIP_ASSERT("lwIP queues FIN when segments become available",
                recovering->pcb == retry && (retry->flags & TF_FIN) && !fin_pending(retry));
    service_stream(recovering, start + FIN_RETRY_MS);
    LWIP_ASSERT("successful FIN retry releases the stream observer",
                !recovering->allocated && !recovering->pcb && !tcp_ext_arg_get(retry, stream_ext_id));
    /* The qualification fixture checks for empty pools before user sockets
     * come online. Drop the probe's already detached closing PCB. */
    tcp_abort(retry);
    kprintf("native lwIP bounded TCP FIN retirement: PASS\r\n");
}
#endif

#if CONF_WITH_NATIVE_IP
static BOOL stream_pcb_in_zone(const struct tcp_pcb *pcb, unsigned zone)
{
    return lwip_address_in_zone(&pcb->local_ip, zone) ||
           lwip_address_in_zone(&pcb->remote_ip, zone);
}

static void abandon_tcp_scope(struct tcp_pcb *pcb, unsigned zone)
{
    while (pcb) {
        struct tcp_pcb *next = pcb->next;

        if (stream_pcb_in_zone(pcb, zone))
            tcp_abandon(pcb, 0);
        pcb = next;
    }
}

void lwip_stream_retire_scope(unsigned zone)
{
    unsigned i;

    ptos_lwip_assert_core();
    for (i = 0; i < ARRAY_SIZE(streams); i++) {
        LWIP_STREAM *stream = &streams[i];
        struct tcp_pcb *pcb = stream->pcb;

        if (!pcb || !stream_pcb_in_zone(pcb, zone))
            continue;

        if (pcb->state == LISTEN) {
            while (stream->status.pending)
                lwip_stream_close(stream->pending[--stream->status.pending]);
            if (tcp_close(pcb) != ERR_OK)
                panic("lwIP: close retired scoped TCP listener");
        } else {
            tcp_abandon(pcb, 0);
        }
        stream->pcb = NULL;
        if (stream->retirement == STREAM_LIVE) {
            stream->status.state = STREAM_FAILED;
            stream->status.error = EACCDN;
            stream->status.writable = 0;
            stream->status.eof = TRUE;
            fpoll_notify();
        }
    }
    /* Transport cleanup may outlive its XFS description. No PCB from a
     * retired zone can survive into the next user of that lwIP index. */
    abandon_tcp_scope(tcp_active_pcbs, zone);
    abandon_tcp_scope(tcp_tw_pcbs, zone);
}
#endif

static LONG stream_open(LWIP_STREAM_REQUEST *request)
{
    LWIP_STREAM *stream = allocate_stream();

    if (!stream)
        return ENHNDL;
    stream->family = request->family;
    stream->status.options.send_limit = TCP_SND_BUF;
    stream->status.options.receive_limit = TCP_WND;
    stream->pcb = tcp_new_ip_type(lwip_socket_ip_type(request->family, FALSE));
    if (!stream->pcb) {
        stream->allocated = FALSE;
        return ENSMEM;
    }
#if CONF_WITH_LWIP_LOOPBACK_TEST
    tcp_bind_netif(stream->pcb, lwip_test_loopback());
#endif
    lwip_pack_name(&stream->status.local, stream->family, &stream->pcb->local_ip, 0);
    request->stream = stream;
    return E_OK;
}

static LONG stream_listen(LWIP_STREAM *stream, LONG backlog)
{
    struct tcp_pcb *listener;
    err_t error;

    if (backlog < 0 || (stream->status.state != STREAM_NEW && stream->status.state != STREAM_LISTENING))
        return EINVAL;
    if (stream->status.state == STREAM_NEW) {
        if (!stream->pcb->local_port) {
            error = lwip_tcp_bind_port(stream->pcb, &stream->pcb->local_ip, 0);
            if (error != ERR_OK)
                return stream_error(error);
            lwip_pack_name(&stream->status.local, stream->family, &stream->pcb->local_ip, stream->pcb->local_port);
        }
        listener = tcp_listen_with_backlog_and_err(stream->pcb, ACCEPT_LIMIT, &error);
        if (!listener)
            return stream_error(error);
        stream->pcb = listener;
        tcp_arg(listener, stream);
        tcp_accept(listener, stream_accept);
        stream->status.state = STREAM_LISTENING;
    }
    stream->backlog = LWIP_MIN(backlog ? (ULONG)backlog : 1, ACCEPT_LIMIT);
    return E_OK;
}

static LONG stream_connect(LWIP_STREAM *stream, const ip_addr_t *address, UWORD port)
{
    struct tcp_pcb *pcb = stream->pcb;
    ip_addr_t old_local, old_remote;
    u16_t old_local_port, old_remote_port;
    BOOL staged_bind;
    err_t error;
#if CONF_WITH_NATIVE_IP
    struct netif *netif;
#endif

    switch (stream->status.state) {
    case STREAM_CONNECTING: return EALREADY;
    case STREAM_CONNECTED: return EISCONN;
    case STREAM_FAILED: return stream->status.error ? stream->status.error : ENOTCONN;
    case STREAM_LISTENING: return EINVAL;
    default: break;
    }
    if (!IP_ADDR_PCB_VERSION_MATCH(pcb, address))
        return EAFNOSUPPORT;
#if CONF_WITH_NATIVE_IP
    if (ip_addr_ismulticast(address))
        return EINVAL;
    if (!lwip_socket_same_zone(&pcb->local_ip, address))
        return EACCDN;
    if (ip_addr_isloopback(&pcb->local_ip) && !lwip_socket_local_address(address))
        return EACCDN;
    netif = pcb->netif_idx ? netif_get_by_index(pcb->netif_idx) : ip_route(&pcb->local_ip, address);
    if (!netif)
        return EACCDN;
    if (ip_addr_isbroadcast(address, netif))
        return EINVAL;
#endif
    old_local = pcb->local_ip;
    old_remote = pcb->remote_ip;
    old_local_port = pcb->local_port;
    old_remote_port = pcb->remote_port;
    staged_bind = !old_local_port;
    if (staged_bind) {
        error = lwip_tcp_bind_port(pcb, &old_local, 0);
        if (error != ERR_OK)
            return stream_error(error);
    }
    error = tcp_connect(pcb, address, port, stream_connected);
    if (error != ERR_OK) {
        /* A successfully queued SYN moves a bound PCB into the active
         * list. Before that commit, roll back a staged ephemeral bind. */
        if (staged_bind)
            TCP_RMV(&tcp_bound_pcbs, pcb);
        pcb->local_ip = old_local;
        pcb->remote_ip = old_remote;
        pcb->local_port = old_local_port;
        pcb->remote_port = old_remote_port;
        return stream_error(error);
    }
    attach_stream(stream, pcb);
    stream->status.state = STREAM_CONNECTING;
    lwip_pack_name(&stream->status.local, stream->family, &pcb->local_ip, pcb->local_port);
    return E_OK;
}

#if CONF_WITH_LWIP_LOOPBACK_TEST
void lwip_probe_tcp_bind_rollback(void)
{
    LWIP_STREAM_REQUEST request = {.family = PTOS_AF_INET};
    struct tcp_pcb *bound_before = tcp_bound_pcbs;
    void *held[MEMP_NUM_TCP_SEG];
    ip_addr_t peer;
    unsigned count = 0;

    LWIP_ASSERT("open a stream for ephemeral rollback", stream_open(&request) == E_OK);
    while (count < ARRAY_SIZE(held) && (held[count] = memp_malloc(MEMP_TCP_SEG)) != NULL)
        count++;
    IP_ADDR4(&peer, 127, 0, 0, 1);
    LWIP_ASSERT("SYN allocation fails with exhausted segments",
                stream_connect(request.stream, &peer, 443) == EAGAIN);
    LWIP_ASSERT("failed connect removed its temporary binding",
                request.stream->status.state == STREAM_NEW && !request.stream->pcb->local_port &&
                ip_addr_isany(&request.stream->pcb->local_ip) && tcp_bound_pcbs == bound_before);
    while (count)
        memp_free(MEMP_TCP_SEG, held[--count]);
    tcp_abort(request.stream->pcb);
    request.stream->pcb = NULL;
    release_stream(request.stream);
}
#endif

static LONG stream_send(LWIP_STREAM *stream, const LWIP_STREAM_REQUEST *request)
{
    struct tcp_pcb *pcb = stream->pcb;
    unsigned length;
    err_t error;

    if (stream->status.write_closed || stream->status.state == STREAM_FAILED)
        return EPIPE;
    if (stream->status.state != STREAM_CONNECTED)
        return ENOTCONN;
    if (!pcb)
        return EPIPE;
    length = LWIP_MIN((ULONG)request->count, stream->status.writable);
    if (!length)
        return 0;
    error = tcp_write(pcb, request->payload, length, TCP_WRITE_FLAG_COPY);
    if (error == ERR_MEM || error == ERR_BUF) {
        stream->status.writable = 0;
        return 0;
    }
    if (error != ERR_OK)
        return stream_error(error);
    tcp_output(pcb);
    publish_send_space(stream, pcb);
    return length;
}

static LONG stream_shutdown(LWIP_STREAM *stream, LONG how)
{
    err_t error;

    if (how < 0 || how > 2)
        return EINVAL;
    if (stream->status.state != STREAM_CONNECTED)
        return ENOTCONN;
    if (how != 0 && !stream->status.write_closed) {
        if (stream->pcb) {
            error = tcp_shutdown(stream->pcb, 0, 1);
            if (error != ERR_OK)
                return stream_error(error);
        }
        stream->status.write_closed = TRUE;
        stream->status.writable = 0;
    }
    if (how != 1) {
        stream->read_closed = TRUE;
        stream->status.eof = TRUE;
        lwip_stream_consume(stream, stream->status.readable);
        return_receive_credit(stream);
    }
    fpoll_notify();
    return E_OK;
}

static LONG stream_set_option(LWIP_STREAM *stream, IP_SOCKET_OPTION option, LONG value)
{
    IP_SOCKET_OPTIONS *options = &stream->status.options;
    struct tcp_pcb *pcb = stream->pcb;

    if (option == IP_OPTION_V6ONLY) {
        if (stream->family != PTOS_AF_INET6)
            return ENOPROTOOPT;
        if (stream->status.state != STREAM_NEW || pcb->local_port)
            return EINVAL;
        options->v6only = value != 0;
        IP_SET_TYPE_VAL(pcb->local_ip, lwip_socket_ip_type(stream->family, options->v6only));
        IP_SET_TYPE_VAL(pcb->remote_ip, lwip_socket_ip_type(stream->family, options->v6only));
        return E_OK;
    }
    if (!pcb)
        return ENOTCONN;
    switch (option) {
    case IP_OPTION_REUSEADDR:
        if (pcb->local_port)
            return EINVAL;
        options->reuseaddr = value != 0;
        break;
    case IP_OPTION_KEEPALIVE: options->keepalive = value != 0; break;
    case IP_OPTION_NODELAY: options->nodelay = value != 0; break;
    case IP_OPTION_SNDBUF:
    case IP_OPTION_RCVBUF:
        if (value <= 0)
            return EINVAL;
        if (option == IP_OPTION_SNDBUF) {
            options->send_limit = LWIP_MIN((ULONG)value, TCP_SND_BUF);
            publish_send_space(stream, pcb);
        } else {
            options->receive_limit = LWIP_MIN(LWIP_MAX((ULONG)value, TCP_MSS), TCP_WND);
        }
        return E_OK;
    default: return ENOPROTOOPT;
    }
    apply_tcp_options(options, pcb);
    if (option == IP_OPTION_NODELAY && options->nodelay &&
        stream->status.state == STREAM_CONNECTED && !stream->status.write_closed)
        tcp_output(pcb);
    return E_OK;
}

static LONG dispatch_stream(const LWIP_COMMAND_ARGS *args)
{
    LWIP_STREAM_REQUEST *request = args->context;
    LWIP_STREAM *stream = request->stream;
    ip_addr_t address;
    err_t error;
    LONG rc;

    ptos_lwip_assert_core();
    if (request->operation == STREAM_OPEN)
        return stream_open(request);
    if (stream->retirement != STREAM_LIVE)
        return EIHNDL;
    switch (request->operation) {
    case STREAM_BIND:
        if (stream->status.state != STREAM_NEW || stream->pcb->local_port)
            return EINVAL;
        rc = lwip_unpack_name(&address, stream->family, stream->status.options.v6only, &request->name);
        if (rc != E_OK)
            return rc;
#if CONF_WITH_NATIVE_IP
        if (!lwip_socket_local_address(&address))
            return EACCDN;
#endif
        error = lwip_tcp_bind_port(stream->pcb, &address, request->name.port);
        if (error == ERR_OK)
            lwip_pack_name(&stream->status.local, stream->family, &stream->pcb->local_ip, stream->pcb->local_port);
        return stream_error(error);
    case STREAM_CONNECT:
        rc = lwip_unpack_name(&address, stream->family, stream->status.options.v6only, &request->name);
        if (rc != E_OK)
            return rc;
        return stream_connect(stream, &address, request->name.port);
    case STREAM_LISTEN: return stream_listen(stream, request->count);
    case STREAM_SEND: return stream_send(stream, request);
    case STREAM_SHUTDOWN: return stream_shutdown(stream, request->count);
    case STREAM_SET_OPTION:
        return stream_set_option(stream, request->option, request->count);
    default: return EINVFN;
    }
}

LONG lwip_stream_call(LWIP_STREAM_REQUEST *request)
{
    LONG status = lwip_core_status();

    if (status != E_OK)
        return status;
    return lwip_command_call(dispatch_stream, request);
}

void lwip_stream_close(LWIP_STREAM *stream)
{
    stream->retirement = STREAM_RETIRING;
    fpoll_notify();
}

const LWIP_STREAM_STATUS *lwip_stream_status(const LWIP_STREAM *stream)
{
    return &stream->status;
}

void lwip_stream_clear_error(LWIP_STREAM *stream)
{
    stream->status.error = 0;
    fpoll_notify();
}

void lwip_stream_peek(const LWIP_STREAM *stream, void *data, unsigned length)
{
    unsigned first = LWIP_MIN(length, sizeof(stream->receive) - stream->head);

    memcpy(data, stream->receive + stream->head, first);
    if (first < length)
        memcpy((UBYTE *)data + first, stream->receive, length - first);
}

void lwip_stream_consume(LWIP_STREAM *stream, unsigned length)
{
    stream->head = (stream->head + length) % sizeof(stream->receive);
    stream->status.readable -= length;
    stream->credit += length;
    fpoll_notify();
}

LWIP_STREAM *lwip_stream_pending(const LWIP_STREAM *listener)
{
    return listener->status.pending ? listener->pending[0] : NULL;
}

void lwip_stream_accepted(LWIP_STREAM *listener)
{
    unsigned i;

    listener->status.pending--;
    for (i = 0; i < listener->status.pending; i++)
        listener->pending[i] = listener->pending[i + 1];
    fpoll_notify();
}
