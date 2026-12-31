/* Kernel IP socket name conversion for the lwIP worker. GPL version 2 or later. */
#ifndef PTOS_LWIP_ADDRESS_H
#define PTOS_LWIP_ADDRESS_H

#include "ip_socket_name.h"
#include "socket_abi.h"
#include "string.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"

#if CONF_WITH_NATIVE_IP
static inline BOOL lwip_socket_local_address(const ip_addr_t *address)
{
    struct netif *netif;

    if (ip_addr_isany(address))
        return TRUE;
    NETIF_FOREACH(netif) {
        if (IP_IS_V4(address)) {
            if (ip4_addr_eq(ip_2_ip4(address), netif_ip4_addr(netif)))
                return TRUE;
        } else {
            s8_t index = netif_get_ip6_addr_match(netif, ip_2_ip6(address));

            if (index >= 0 && ip6_addr_isvalid(netif_ip6_addr_state(netif, index)))
                return TRUE;
        }
    }
    return FALSE;
}
#endif

static inline u8_t lwip_socket_ip_type(ULONG family, BOOL v6only)
{
    if (family == PTOS_AF_INET)
        return IPADDR_TYPE_V4;
    return v6only ? IPADDR_TYPE_V6 : IPADDR_TYPE_ANY;
}

static inline void lwip_pack_name(IP_SOCKET_NAME *name, ULONG family, const ip_addr_t *ip, UWORD port)
{
    memset(name, 0, sizeof(*name));
    name->port = port;
    if (IP_IS_V6(ip))
        memcpy(name->address, ip_2_ip6(ip)->addr, 16);
    else if (IP_IS_V4(ip)) {
        unsigned offset = 0;

        if (family == PTOS_AF_INET6) {
            name->address[10] = name->address[11] = 0xff;
            offset = 12;
        }
        memcpy(name->address + offset, &ip_2_ip4(ip)->addr, 4);
    }
}

static inline BOOL lwip_unpack_name(ip_addr_t *ip, ULONG family, BOOL v6only, const IP_SOCKET_NAME *name)
{
    memset(ip, 0, sizeof(*ip));
    if (family == PTOS_AF_INET6) {
        IP_SET_TYPE_VAL(*ip, IPADDR_TYPE_V6);
        memcpy(ip_2_ip6(ip)->addr, name->address, 16);
        if (ip6_addr_isipv4mappedipv6(ip_2_ip6(ip))) {
            if (v6only)
                return FALSE;
            memset(ip, 0, sizeof(*ip));
            IP_SET_TYPE_VAL(*ip, IPADDR_TYPE_V4);
            memcpy(&ip_2_ip4(ip)->addr, name->address + 12, 4);
        } else if (!v6only && ip6_addr_isany(ip_2_ip6(ip))) {
            IP_SET_TYPE_VAL(*ip, IPADDR_TYPE_ANY);
        }
    } else {
        IP_SET_TYPE_VAL(*ip, IPADDR_TYPE_V4);
        memcpy(&ip_2_ip4(ip)->addr, name->address, 4);
    }
    return TRUE;
}

#endif
