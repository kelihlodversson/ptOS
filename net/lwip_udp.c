/* Isolated lwIP UDP worker. GPL version 2 or later. */
#include "emutos.h"
#include "fpoll_kernel.h"
#include "gemerror.h"
#include "lwip_address.h"
#include "lwip_core.h"
#include "lwip_random.h"
#include "lwip_udp.h"
#include "socket_abi.h"
#include "string.h"
#include "lwip/ip.h"
#include "lwip/udp.h"
#include "lwip_commands.h"
#if CONF_WITH_NATIVE_IP
#include "krandom.h"
#include "lwip_xif.h"
#endif

#define UDP_SOCKET_LIMIT 4
#define UDP_RECEIVE_LIMIT 4
#define UDP_RECEIVE_BYTES (UDP_RECEIVE_LIMIT * LWIP_UDP_PAYLOAD)

struct lwip_udp {
    struct udp_pcb *pcb;
    ULONG family;
    unsigned head, queued, queued_bytes;
    BOOL retiring;
    enum { UDP_SCOPE_LIVE, UDP_SCOPE_FAILED, UDP_SCOPE_LOST } scope;
#if CONF_WITH_NATIVE_IP
    ULONG dhcp_id;
    BOOL dhcp_configured;
#endif
    IP_SOCKET_OPTIONS options;
    LWIP_UDP_RECORD records[UDP_RECEIVE_LIMIT];
};

static LWIP_UDP_SOCKET sockets[UDP_SOCKET_LIMIT];

typedef enum { UDP_OPEN, UDP_BIND, UDP_CONNECT, UDP_LOCAL, UDP_PEER, UDP_SEND, UDP_SET_OPTION,
               UDP_DHCP4_SOCKET } UDP_OPERATION;
typedef struct {
    UDP_OPERATION operation;
    LWIP_UDP_SOCKET *udp;
    ULONG family;
    IP_SOCKET_NAME name;
    const void *payload;
    ULONG length;
    BOOL addressed;
    IP_SOCKET_OPTION option;
    LONG value;
#if CONF_WITH_NATIVE_IP
    PTOS_DHCP4_SOCKET *dhcp;
#endif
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

static void udp_received(void *argument, struct udp_pcb *pcb, struct pbuf *buffer,
                         const ip_addr_t *address, u16_t port)
{
    LWIP_UDP_SOCKET *udp = argument;
    unsigned capacity = udp->options.receive_limit;
    unsigned available = capacity > udp->queued_bytes ? capacity - udp->queued_bytes : 0;

    ptos_lwip_assert_core();
#if CONF_WITH_NATIVE_IP
    if (udp->dhcp_id && (port != PTOS_DHCP4_SERVER_PORT || !IP_IS_V4(address) ||
        ip4_addr_isany(ip_2_ip4(address)) ||
        lwip_xif_scope_id(netif_get_index(ip_current_input_netif())) != udp->dhcp_id)) {
        pbuf_free(buffer);
        return;
    }
#endif
    if (udp->pcb == pcb && !udp->retiring && udp->queued < UDP_RECEIVE_LIMIT &&
        buffer->tot_len <= LWIP_UDP_PAYLOAD && buffer->tot_len <= available) {
        LWIP_UDP_RECORD *record = &udp->records[(udp->head + udp->queued) % UDP_RECEIVE_LIMIT];

        if (pbuf_copy_partial(buffer, record->data, buffer->tot_len, 0) == buffer->tot_len) {
            lwip_pack_name(&record->source, udp->family, address, port);
            record->length = buffer->tot_len;
            udp->queued_bytes += record->length;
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

        if (udp->pcb || udp->scope != UDP_SCOPE_LIVE)
            continue;
        udp->pcb = udp_new_ip_type(lwip_socket_ip_type(request->family, FALSE));
        if (!udp->pcb)
            return ENSMEM;
        udp->family = request->family;
        udp->options = (IP_SOCKET_OPTIONS){
            .send_limit = LWIP_UDP_PAYLOAD, .receive_limit = UDP_RECEIVE_BYTES
        };
#if CONF_WITH_LWIP_LOOPBACK_TEST
        udp_bind_netif(udp->pcb, lwip_test_loopback());
#endif
        udp_recv(udp->pcb, udp_received, udp);
        request->udp = udp;
        return E_OK;
    }
    return ENHNDL;
}

#if CONF_WITH_NATIVE_IP
int ptos_lwip_dhcp4_input(const struct netif *input, unsigned source, unsigned destination)
{
    unsigned i, zone;
    ULONG id;

    if (source != lwip_htons(PTOS_DHCP4_SERVER_PORT) || destination != lwip_htons(PTOS_DHCP4_CLIENT_PORT) ||
        !netif_is_up(input) || !netif_is_link_up(input))
        return 0;
    zone = netif_get_index(input);
    id = lwip_xif_scope_id(zone);
    if (!id)
        return 0;
    for (i = 0; i < ARRAY_SIZE(sockets); i++) {
        const LWIP_UDP_SOCKET *udp = &sockets[i];

        if (udp->pcb && !udp->retiring && udp->dhcp_id == id)
            return 1;
    }
    return 0;
}

static LONG udp_dhcp4_socket(LWIP_UDP_SOCKET *udp, PTOS_DHCP4_SOCKET *request)
{
    struct udp_pcb *pcb = udp->pcb;
    struct netif *netif;
    ULONG xid;
    LONG rc;
    unsigned i;

    if (udp->family != PTOS_AF_INET || (pcb->local_port && udp->dhcp_id != request->id))
        return EINVAL;
    if (!udp->dhcp_id) {
        for (i = 0; i < ARRAY_SIZE(sockets); i++) {
            if (sockets[i].pcb && sockets[i].dhcp_id && sockets[i].dhcp_id == request->id)
                return EADDRINUSE;
        }
    }
    netif = lwip_xif_attach(request->id);
    if (!netif)
        return EUNDEV;
    if ((request->flags & PTOS_DHCP4_CONFIGURED) && ip4_addr_isany(netif_ip4_addr(netif)))
        return EACCDN;
    rc = krandom_read(&xid, sizeof(xid));
    if (rc < 0)
        return rc;
    if (!udp->dhcp_id) {
        err_t error;
        u8_t options = pcb->so_options;

        ip_set_option(pcb, SOF_BROADCAST | SOF_REUSEADDR);
        error = udp_bind(pcb, IP4_ADDR_ANY, PTOS_DHCP4_CLIENT_PORT);
        if (error != ERR_OK) {
            pcb->so_options = options;
            return udp_error(error);
        }
        udp_bind_netif(pcb, netif);
        udp->dhcp_id = request->id;
    }
    udp->dhcp_configured = (request->flags & PTOS_DHCP4_CONFIGURED) != 0;
    request->xid = xid;
    return E_OK;
}
#endif

static LONG udp_send_request(struct udp_pcb *pcb, const UDP_REQUEST *request, const ip_addr_t *address)
{
    struct pbuf *buffer;
    err_t error;

#if CONF_WITH_NATIVE_IP
    const ip_addr_t *destination = request->addressed ? address : &pcb->remote_ip;
    const LWIP_UDP_SOCKET *udp = request->udp;
    struct netif *netif = NULL;
    const ip_addr_t *source = IP4_ADDR_ANY;

    if (udp->dhcp_id) {
        if (!request->addressed || request->name.port != PTOS_DHCP4_SERVER_PORT ||
            ip4_addr_isloopback(ip_2_ip4(address)) || ip4_addr_isany(ip_2_ip4(address)) ||
            ip4_addr_ismulticast(ip_2_ip4(address)) ||
            (!udp->dhcp_configured && !ip4_addr_eq(ip_2_ip4(address), IP4_ADDR_BROADCAST)))
            return EACCDN;
        netif = netif_get_by_index(pcb->netif_idx);
        if (!netif || !netif_is_up(netif) || !netif_is_link_up(netif))
            return EAGAIN;
        if (udp->dhcp_configured) {
            source = netif_ip_addr4(netif);
            if (ip_addr_isany(source))
                return EACCDN;
        }
    }

    if (!lwip_socket_same_zone(&pcb->local_ip, destination))
        return EACCDN;
#endif
    if (!request->addressed && !(pcb->flags & UDP_FLAGS_CONNECTED))
        return ENOTCONN;
    if (request->length > request->udp->options.send_limit)
        return EMSGSIZE;
    buffer = pbuf_alloc(PBUF_TRANSPORT, request->length, PBUF_RAM);
    if (!buffer)
        return EAGAIN;
    error = request->length ? pbuf_take(buffer, request->payload, request->length) : ERR_OK;
    if (error == ERR_OK && !pcb->local_port)
        error = lwip_udp_bind_port(pcb, &pcb->local_ip, 0);
    if (error == ERR_OK) {
#if CONF_WITH_NATIVE_IP
        if (netif)
            error = udp_sendto_if_src(pcb, buffer, address, request->name.port, netif, source);
        else
#endif
            error = request->addressed ? udp_sendto(pcb, buffer, address, request->name.port) :
                                        udp_send(pcb, buffer);
    }
    pbuf_free(buffer);
    return error == ERR_OK ? (LONG)request->length : udp_error(error);
}

static LONG udp_set_option(LWIP_UDP_SOCKET *udp, IP_SOCKET_OPTION option, LONG value)
{
    struct udp_pcb *pcb = udp->pcb;

    switch (option) {
    case IP_OPTION_REUSEADDR:
        if (pcb->local_port)
            return EINVAL;
        udp->options.reuseaddr = value != 0;
        if (udp->options.reuseaddr)
            ip_set_option(pcb, SOF_REUSEADDR);
        else
            ip_reset_option(pcb, SOF_REUSEADDR);
        break;
    case IP_OPTION_SNDBUF:
    case IP_OPTION_RCVBUF:
        if (value <= 0)
            return EINVAL;
        if (option == IP_OPTION_SNDBUF)
            udp->options.send_limit = LWIP_MIN((ULONG)value, LWIP_UDP_PAYLOAD);
        else
            udp->options.receive_limit = LWIP_MIN((ULONG)value, UDP_RECEIVE_BYTES);
        break;
    case IP_OPTION_V6ONLY:
        if (udp->family != PTOS_AF_INET6)
            return ENOPROTOOPT;
        if (pcb->local_port)
            return EINVAL;
        udp->options.v6only = value != 0;
        IP_SET_TYPE_VAL(pcb->local_ip, lwip_socket_ip_type(udp->family, udp->options.v6only));
        IP_SET_TYPE_VAL(pcb->remote_ip, lwip_socket_ip_type(udp->family, udp->options.v6only));
        break;
    default:
        return ENOPROTOOPT;
    }
    return E_OK;
}

static LONG dispatch_udp(const LWIP_COMMAND_ARGS *args)
{
    UDP_REQUEST *request = args->context;
    LWIP_UDP_SOCKET *udp = request->udp;
    struct udp_pcb *pcb;
    ip_addr_t address;
    err_t error;
    LONG rc;

    ptos_lwip_assert_core();
    if (request->operation == UDP_OPEN)
        return udp_allocate(request);
    if (udp->scope != UDP_SCOPE_LIVE)
        return EACCDN;
    if (udp->retiring || !udp->pcb)
        return EIHNDL;
    pcb = udp->pcb;
    switch (request->operation) {
    case UDP_BIND:
        if (pcb->local_port)
            return EINVAL;
        rc = lwip_unpack_name(&address, udp->family, udp->options.v6only, &request->name);
        if (rc != E_OK)
            return rc;
#if CONF_WITH_NATIVE_IP
        if (request->name.port == PTOS_DHCP4_CLIENT_PORT &&
            (udp->family == PTOS_AF_INET || !udp->options.v6only))
            return EACCDN;
        if (!lwip_socket_local_address(&address))
            return EACCDN;
#endif
        return udp_error(lwip_udp_bind_port(pcb, &address, request->name.port));
    case UDP_CONNECT:
#if CONF_WITH_NATIVE_IP
        if (udp->dhcp_id)
            return EOPNOTSUPP;
#endif
        rc = lwip_unpack_name(&address, udp->family, udp->options.v6only, &request->name);
        if (rc != E_OK)
            return rc;
        if (!IP_ADDR_PCB_VERSION_MATCH(pcb, &address))
            return EAFNOSUPPORT;
#if CONF_WITH_NATIVE_IP
        if (!lwip_socket_same_zone(&pcb->local_ip, &address))
            return EACCDN;
#endif
        if (!pcb->local_port) {
            error = lwip_udp_bind_port(pcb, &pcb->local_ip, 0);
            if (error != ERR_OK)
                return udp_error(error);
        }
        return udp_error(udp_connect(pcb, &address, request->name.port));
    case UDP_LOCAL: {
        const ip_addr_t *local = &pcb->local_ip;

        if ((pcb->flags & UDP_FLAGS_CONNECTED) && ip_addr_isany(local)) {
            struct netif *netif = pcb->netif_idx ? netif_get_by_index(pcb->netif_idx) :
                                  ip_route(local, &pcb->remote_ip);
            const ip_addr_t *source = netif ? ip_netif_get_local_ip(netif, &pcb->remote_ip) : NULL;

            if (source)
                local = source;
        }
        lwip_pack_name(&request->name, udp->family, local, pcb->local_port);
        return E_OK;
    }
    case UDP_PEER:
        if (!(pcb->flags & UDP_FLAGS_CONNECTED))
            return ENOTCONN;
        lwip_pack_name(&request->name, udp->family, &pcb->remote_ip, pcb->remote_port);
        return E_OK;
    case UDP_SEND:
        if (request->addressed) {
            rc = lwip_unpack_name(&address, udp->family, udp->options.v6only, &request->name);
            if (rc != E_OK)
                return rc;
            if (!IP_ADDR_PCB_VERSION_MATCH(pcb, &address))
                return EAFNOSUPPORT;
        }
        return udp_send_request(pcb, request, &address);
    case UDP_SET_OPTION:
        return udp_set_option(udp, request->option, request->value);
#if CONF_WITH_NATIVE_IP
    case UDP_DHCP4_SOCKET:
        return udp_dhcp4_socket(udp, request->dhcp);
#endif
    default:
        return EINVFN;
    }
}

LONG lwip_udp_open(ULONG family, LWIP_UDP_SOCKET **udp)
{
    UDP_REQUEST request = {.operation = UDP_OPEN, .family = family};
    LONG rc = lwip_core_status();

    if (rc != E_OK)
        return rc;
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
            if (udp->pcb)
                udp_remove(udp->pcb);
            udp->pcb = NULL;
            udp->scope = UDP_SCOPE_LIVE;
#if CONF_WITH_NATIVE_IP
            udp->dhcp_id = 0;
            udp->dhcp_configured = FALSE;
#endif
            udp->head = udp->queued = udp->queued_bytes = 0;
            udp->retiring = FALSE;
        }
    }
}

LONG lwip_udp_bind(LWIP_UDP_SOCKET *udp, const IP_SOCKET_NAME *name)
{
    UDP_REQUEST request = {.operation = UDP_BIND, .udp = udp, .name = *name};
    return lwip_command_call(dispatch_udp, &request);
}

LONG lwip_udp_connect(LWIP_UDP_SOCKET *udp, const IP_SOCKET_NAME *name)
{
    UDP_REQUEST request = {.operation = UDP_CONNECT, .udp = udp, .name = *name};
    return lwip_command_call(dispatch_udp, &request);
}

const IP_SOCKET_OPTIONS *lwip_udp_options(const LWIP_UDP_SOCKET *udp)
{
    return &udp->options;
}

LONG lwip_udp_set_option(LWIP_UDP_SOCKET *udp, IP_SOCKET_OPTION option, LONG value)
{
    UDP_REQUEST request = {.operation = UDP_SET_OPTION, .udp = udp, .option = option, .value = value};
    return lwip_command_call(dispatch_udp, &request);
}

LONG lwip_udp_name(LWIP_UDP_SOCKET *udp, BOOL peer, IP_SOCKET_NAME *name)
{
    UDP_REQUEST request = {.operation = peer ? UDP_PEER : UDP_LOCAL, .udp = udp};
    LONG rc = lwip_command_call(dispatch_udp, &request);

    if (rc == E_OK)
        *name = request.name;
    return rc;
}

LONG lwip_udp_send(LWIP_UDP_SOCKET *udp, const IP_SOCKET_NAME *name, const void *payload, ULONG length)
{
    UDP_REQUEST request = {.operation = UDP_SEND, .udp = udp, .length = length,
                           .payload = payload, .addressed = name != NULL};

    if (length > LWIP_UDP_PAYLOAD)
        return EMSGSIZE;
    if (name)
        request.name = *name;
    return lwip_command_call(dispatch_udp, &request);
}

BOOL lwip_udp_scope_lost(const LWIP_UDP_SOCKET *udp)
{
    return udp->scope != UDP_SCOPE_LIVE;
}

LONG lwip_udp_scope_error(const LWIP_UDP_SOCKET *udp)
{
    return udp->scope == UDP_SCOPE_FAILED ? EACCDN : E_OK;
}

void lwip_udp_clear_scope_error(LWIP_UDP_SOCKET *udp)
{
    if (udp->scope == UDP_SCOPE_FAILED) {
        udp->scope = UDP_SCOPE_LOST;
        fpoll_notify();
    }
}

#if CONF_WITH_NATIVE_IP
LONG lwip_udp_dhcp4_socket(LWIP_UDP_SOCKET *udp, PTOS_DHCP4_SOCKET *config)
{
    UDP_REQUEST request = {.operation = UDP_DHCP4_SOCKET, .udp = udp, .dhcp = config};

    return lwip_command_call(dispatch_udp, &request);
}

void lwip_udp_retire_scope(unsigned zone)
{
    unsigned i;

    ptos_lwip_assert_core();
    for (i = 0; i < ARRAY_SIZE(sockets); i++) {
        LWIP_UDP_SOCKET *udp = &sockets[i];
        struct udp_pcb *pcb = udp->pcb;

        if (!pcb || (!(udp->dhcp_id && pcb->netif_idx == zone) &&
                     !lwip_address_in_zone(&pcb->local_ip, zone) &&
                     !lwip_address_in_zone(&pcb->remote_ip, zone)))
            continue;
        udp_remove(pcb);
        udp->pcb = NULL;
        udp->head = udp->queued = udp->queued_bytes = 0;
        udp->scope = UDP_SCOPE_FAILED;
        fpoll_notify();
    }
}
#endif

const LWIP_UDP_RECORD *lwip_udp_peek(const LWIP_UDP_SOCKET *udp)
{
    return udp->queued ? &udp->records[udp->head] : NULL;
}

void lwip_udp_pop(LWIP_UDP_SOCKET *udp)
{
    udp->queued_bytes -= udp->records[udp->head].length;
    udp->head = (udp->head + 1) % UDP_RECEIVE_LIMIT;
    udp->queued--;
}
