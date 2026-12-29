/* Isolated lwIP UDP worker. GPL version 2 or later. */
#include "emutos.h"
#include "fpoll_kernel.h"
#include "gemerror.h"
#include "lwip_core.h"
#include "lwip_udp.h"
#include "socket_abi.h"
#include "string.h"
#include "lwip/udp.h"
#include "lwip_commands.h"

#define UDP_SOCKET_LIMIT 4
#define UDP_RECEIVE_LIMIT 4

struct lwip_udp {
    struct udp_pcb *pcb;
    ULONG family;
    unsigned head, queued;
    BOOL retiring;
    LWIP_UDP_RECORD records[UDP_RECEIVE_LIMIT];
};

static LWIP_UDP_SOCKET sockets[UDP_SOCKET_LIMIT];

typedef enum { UDP_OPEN, UDP_BIND, UDP_CONNECT, UDP_LOCAL, UDP_PEER, UDP_SEND } UDP_OPERATION;
typedef struct {
    UDP_OPERATION operation;
    LWIP_UDP_SOCKET *udp;
    ULONG family;
    LWIP_UDP_NAME name;
    const void *payload;
    ULONG length;
    BOOL addressed;
} UDP_REQUEST;

static LONG udp_error(err_t error)
{
    switch (error) {
    case ERR_OK: return E_OK;
    case ERR_MEM: case ERR_BUF: return EAGAIN;
    case ERR_USE: return EADDRINUSE;
    case ERR_RTE: return EACCDN;
    case ERR_CONN: return ENOTCONN;
    case ERR_VAL: case ERR_ARG: return EINVAL;
    default: return EGENRL;
    }
}

static void pack_name(LWIP_UDP_NAME *name, const ip_addr_t *ip, UWORD port)
{
    memset(name, 0, sizeof(*name));
    name->port = port;
    if (IP_IS_V6(ip))
        memcpy(name->address, ip_2_ip6(ip)->addr, 16);
    else
        memcpy(name->address, &ip_2_ip4(ip)->addr, 4);
}

static void unpack_name(ip_addr_t *ip, ULONG family, const LWIP_UDP_NAME *name)
{
    memset(ip, 0, sizeof(*ip));
    if (family == PTOS_AF_INET6) {
        IP_SET_TYPE_VAL(*ip, IPADDR_TYPE_V6);
        memcpy(ip_2_ip6(ip)->addr, name->address, 16);
    } else {
        IP_SET_TYPE_VAL(*ip, IPADDR_TYPE_V4);
        memcpy(&ip_2_ip4(ip)->addr, name->address, 4);
    }
}

static void udp_received(void *argument, struct udp_pcb *pcb, struct pbuf *buffer,
                         const ip_addr_t *address, u16_t port)
{
    LWIP_UDP_SOCKET *udp = argument;

    ptos_lwip_assert_core();
    if (udp->pcb == pcb && !udp->retiring && udp->queued < UDP_RECEIVE_LIMIT &&
        buffer->tot_len <= LWIP_UDP_PAYLOAD) {
        LWIP_UDP_RECORD *record = &udp->records[(udp->head + udp->queued) % UDP_RECEIVE_LIMIT];

        if (pbuf_copy_partial(buffer, record->data, buffer->tot_len, 0) == buffer->tot_len) {
            pack_name(&record->source, address, port);
            record->length = buffer->tot_len;
            udp->queued++;
            fpoll_notify();
        }
    }
    pbuf_free(buffer);
}

static LONG udp_allocate(UDP_REQUEST *request)
{
    unsigned i;

    for (i = 0; i < ARRAY_SIZE(sockets); i++) {
        LWIP_UDP_SOCKET *udp = &sockets[i];

        if (udp->pcb)
            continue;
        udp->pcb = udp_new_ip_type(request->family == PTOS_AF_INET6 ? IPADDR_TYPE_V6 : IPADDR_TYPE_V4);
        if (!udp->pcb)
            return ENSMEM;
        udp->family = request->family;
        udp_recv(udp->pcb, udp_received, udp);
        request->udp = udp;
        return E_OK;
    }
    return ENHNDL;
}

static LONG udp_send_request(struct udp_pcb *pcb, const UDP_REQUEST *request, const ip_addr_t *address)
{
    struct pbuf *buffer;
    err_t error;

    if (!request->addressed && !(pcb->flags & UDP_FLAGS_CONNECTED))
        return ENOTCONN;
    buffer = pbuf_alloc(PBUF_TRANSPORT, request->length, PBUF_RAM);
    if (!buffer)
        return EAGAIN;
    error = request->length ? pbuf_take(buffer, request->payload, request->length) : ERR_OK;
    if (error == ERR_OK)
        error = request->addressed ? udp_sendto(pcb, buffer, address, request->name.port) :
                                    udp_send(pcb, buffer);
    pbuf_free(buffer);
    return error == ERR_OK ? (LONG)request->length : udp_error(error);
}

static LONG dispatch_udp(const LWIP_COMMAND_ARGS *args)
{
    UDP_REQUEST *request = args->context;
    struct udp_pcb *pcb;
    ip_addr_t address;

    ptos_lwip_assert_core();
    if (request->operation == UDP_OPEN)
        return udp_allocate(request);
    if (request->udp->retiring || !request->udp->pcb)
        return EIHNDL;
    pcb = request->udp->pcb;
    unpack_name(&address, request->udp->family, &request->name);
    switch (request->operation) {
    case UDP_BIND:
        if (pcb->local_port)
            return EINVAL;
        return udp_error(udp_bind(pcb, &address, request->name.port));
    case UDP_CONNECT:
        return udp_error(udp_connect(pcb, &address, request->name.port));
    case UDP_LOCAL: {
        const ip_addr_t *local = &pcb->local_ip;

        /* A connected wildcard PCB sends from the only loopback address
         * for this family, which is also the peer's address. */
        if ((pcb->flags & UDP_FLAGS_CONNECTED) && ip_addr_isany(local))
            local = &pcb->remote_ip;
        pack_name(&request->name, local, pcb->local_port);
        return E_OK;
    }
    case UDP_PEER:
        if (!(pcb->flags & UDP_FLAGS_CONNECTED))
            return ENOTCONN;
        pack_name(&request->name, &pcb->remote_ip, pcb->remote_port);
        return E_OK;
    case UDP_SEND:
        return udp_send_request(pcb, request, &address);
    default:
        return EINVFN;
    }
}

LONG lwip_udp_open(ULONG family, LWIP_UDP_SOCKET **udp)
{
    UDP_REQUEST request = {.operation = UDP_OPEN, .family = family};
    LONG rc;

    if (!lwip_core_qualified())
        return EACCDN;
    rc = lwip_command_call(dispatch_udp, &request);
    if (rc == E_OK)
        *udp = request.udp;
    return rc;
}

void lwip_udp_close(LWIP_UDP_SOCKET *udp)
{
    /* XFS retains its description during a call. Last close only marks the
     * worker-owned PCB for retirement and works during shutdown cleanup. */
    udp->retiring = TRUE;
    fpoll_notify();
}

void lwip_udp_retire(void)
{
    unsigned i;

    ptos_lwip_assert_core();
    for (i = 0; i < ARRAY_SIZE(sockets); i++) {
        LWIP_UDP_SOCKET *udp = &sockets[i];

        if (udp->retiring) {
            udp_remove(udp->pcb);
            udp->pcb = NULL;
            udp->head = udp->queued = 0;
            udp->retiring = FALSE;
        }
    }
}

LONG lwip_udp_bind(LWIP_UDP_SOCKET *udp, const LWIP_UDP_NAME *name)
{
    UDP_REQUEST request = {.operation = UDP_BIND, .udp = udp, .name = *name};
    return lwip_command_call(dispatch_udp, &request);
}

LONG lwip_udp_connect(LWIP_UDP_SOCKET *udp, const LWIP_UDP_NAME *name)
{
    UDP_REQUEST request = {.operation = UDP_CONNECT, .udp = udp, .name = *name};
    return lwip_command_call(dispatch_udp, &request);
}

LONG lwip_udp_name(LWIP_UDP_SOCKET *udp, BOOL peer, LWIP_UDP_NAME *name)
{
    UDP_REQUEST request = {.operation = peer ? UDP_PEER : UDP_LOCAL, .udp = udp};
    LONG rc = lwip_command_call(dispatch_udp, &request);

    if (rc == E_OK)
        *name = request.name;
    return rc;
}

LONG lwip_udp_send(LWIP_UDP_SOCKET *udp, const LWIP_UDP_NAME *name, const void *payload, ULONG length)
{
    UDP_REQUEST request = {.operation = UDP_SEND, .udp = udp, .length = length,
                           .payload = payload, .addressed = name != NULL};

    if (length > LWIP_UDP_PAYLOAD)
        return EMSGSIZE;
    if (name)
        request.name = *name;
    return lwip_command_call(dispatch_udp, &request);
}

const LWIP_UDP_RECORD *lwip_udp_peek(const LWIP_UDP_SOCKET *udp)
{
    return udp->queued ? &udp->records[udp->head] : NULL;
}

void lwip_udp_pop(LWIP_UDP_SOCKET *udp)
{
    udp->head = (udp->head + 1) % UDP_RECEIVE_LIMIT;
    udp->queued--;
}
