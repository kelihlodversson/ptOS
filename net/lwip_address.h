/* Kernel IP socket name conversion for the lwIP worker. GPL version 2 or later. */
#ifndef PTOS_LWIP_ADDRESS_H
#define PTOS_LWIP_ADDRESS_H

#include "ip_socket_name.h"
#include "socket_abi.h"
#include "string.h"
#include "lwip/ip_addr.h"

static inline void lwip_pack_name(IP_SOCKET_NAME *name, const ip_addr_t *ip, UWORD port)
{
    memset(name, 0, sizeof(*name));
    name->port = port;
    if (IP_IS_V6(ip))
        memcpy(name->address, ip_2_ip6(ip)->addr, 16);
    else
        memcpy(name->address, &ip_2_ip4(ip)->addr, 4);
}

static inline void lwip_unpack_name(ip_addr_t *ip, ULONG family, const IP_SOCKET_NAME *name)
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

#endif
