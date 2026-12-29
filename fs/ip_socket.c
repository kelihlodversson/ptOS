/* Shared XFS IP address marshalling. GPL version 2 or later. */
#include "emutos.h"
#include "bdosstub.h"
#include "gemerror.h"
#include "ip_socket.h"
#include "ksched.h"
#include "string.h"
#include "user_callback.h"

typedef union {
    PTOS_SOCKADDR_IN v4;
    PTOS_SOCKADDR_IN6 v6;
} IP_ADDRESS;

BOOL ip_socket_can_wait(void)
{
#if CONF_WITH_USER_CALLBACKS
    if (user_callback_active())
        return FALSE;
#endif
    return ksched_spawn_allowed() && ksched_exit_thread(run);
}

ULONG ip_socket_address_size(ULONG family)
{
    return family == PTOS_AF_INET6 ? sizeof(PTOS_SOCKADDR_IN6) : sizeof(PTOS_SOCKADDR_IN);
}

LONG ip_socket_read_name(ULONG family, ULONG address, ULONG length, BOOL bind, IP_SOCKET_NAME *name)
{
    static const UBYTE zero[16] = {0};
    static const UBYTE loop4[4] = {127, 0, 0, 1};
    static const UBYTE loop6[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    IP_ADDRESS value;
    const UBYTE *bytes, *loop;
    unsigned size;
    LONG rc;

    if (length != ip_socket_address_size(family))
        return EINVAL;
    rc = socket_copy_user(address, &value, length, FALSE);
    if (rc != E_OK)
        return rc;
    if (value.v4.family != family)
        return EAFNOSUPPORT;
    if (family == PTOS_AF_INET6) {
        if (value.v6.scope || memcmp(value.v6.flowinfo, zero, 4))
            return EINVAL;
        bytes = value.v6.address;
        loop = loop6;
        size = sizeof(loop6);
    } else {
        if (memcmp(value.v4.padding, zero, sizeof(value.v4.padding)))
            return EINVAL;
        bytes = value.v4.address;
        loop = loop4;
        size = sizeof(loop4);
    }
    if (memcmp(bytes, loop, size) && (!bind || memcmp(bytes, zero, size)))
        return EACCDN;
    memset(name, 0, sizeof(*name));
    name->port = ((UWORD)value.v4.port[0] << 8) | value.v4.port[1];
    memcpy(name->address, bytes, size);
    return name->port || bind ? E_OK : EINVAL;
}

LONG ip_socket_write_name(ULONG family, SOCKET_ADDRESS_OUTPUT *out, const IP_SOCKET_NAME *name)
{
    IP_ADDRESS value = {0};

    if (family == PTOS_AF_INET6) {
        value.v6.family = PTOS_AF_INET6;
        value.v6.port[0] = name->port >> 8;
        value.v6.port[1] = name->port;
        memcpy(value.v6.address, name->address, sizeof(value.v6.address));
    } else {
        value.v4.family = PTOS_AF_INET;
        value.v4.port[0] = name->port >> 8;
        value.v4.port[1] = name->port;
        memcpy(value.v4.address, name->address, sizeof(value.v4.address));
    }
    return socket_write_address(out, &value, ip_socket_address_size(family));
}
