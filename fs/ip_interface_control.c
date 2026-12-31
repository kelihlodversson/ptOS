/* XFS controls for native and FreeMiNT IP interface configuration. GPL v2 or later. */
#include "emutos.h"
#include "bdosstub.h"
#include "fpipe.h"
#include "gemerror.h"
#include "ip_socket.h"
#include "ptos_xif_core.h"
#include "string.h"
#include "../net/lwip_commands.h"
#include "../net/lwip_xif.h"

static BOOL interface_spec(UWORD command, XFS_IOCTL_SPEC *spec)
{
    switch (command) {
    case PTOS_IP_IF_SET:
        spec->kind = XFS_IOCTL_IN;
        spec->size = sizeof(PTOS_IP_IF_CONFIG);
        return TRUE;
    case PTOS_IP_IF_GET:
    case PTOS_IP_IF_NEXT:
        spec->kind = XFS_IOCTL_INOUT;
        spec->size = sizeof(PTOS_IP_IF_CONFIG);
        return TRUE;
    case PTOS_IP_IF_STATS:
        spec->kind = XFS_IOCTL_INOUT;
        spec->size = sizeof(PTOS_IP_IF_STATS_REQUEST);
        return TRUE;
    case GEMDOS_SIOCSIFFLAGS:
    case GEMDOS_SIOCSIFADDR:
    case GEMDOS_SIOCSIFNETMASK:
        spec->kind = XFS_IOCTL_IN;
        spec->size = sizeof(PTOS_MINT_IFREQ);
        return TRUE;
    case GEMDOS_SIOCGIFFLAGS:
    case GEMDOS_SIOCGIFADDR:
    case GEMDOS_SIOCGIFBRDADDR:
    case GEMDOS_SIOCGIFNETMASK:
    case GEMDOS_SIOCGIFMTU:
    case GEMDOS_SIOCGIFSTATS:
    case GEMDOS_SIOCGIFHWADDR:
        spec->kind = XFS_IOCTL_INOUT;
        spec->size = sizeof(PTOS_MINT_IFREQ);
        return TRUE;
    default:
        return FALSE;
    }
}

BOOL ip_socket_interface_ioctl(UWORD command)
{
    XFS_IOCTL_SPEC spec;

    return interface_spec(command, &spec);
}

long _cdecl ip_socket_ioctl_spec(const FILEPTR *fp, UWORD command, XFS_IOCTL_SPEC *spec)
{
    UNUSED(fp);
    if (interface_spec(command, spec))
        return E_OK;
    switch (command) {
    case GEMDOS_F_SETFL:
        spec->kind = XFS_IOCTL_SCALAR;
        spec->size = 0;
        return E_OK;
    case GEMDOS_FIONREAD:
    case GEMDOS_FIONWRITE:
    case GEMDOS_FIOEXCEPT:
        spec->kind = XFS_IOCTL_OUT;
        spec->size = sizeof(LONG);
        return E_OK;
    default:
        return EINVFN;
    }
}

static LONG find_legacy_interface(const PTOS_MINT_IFREQ *interface, struct ptos_xif_info *result)
{
    const char *name = interface->name;
    struct ptos_xif_info entry;
    ULONG after = 0;
    unsigned unit = 0, prefix = 0, length = 0, i;

    while (length < sizeof(interface->name) && name[length])
        length++;
    if (length == sizeof(interface->name))
        return EINVAL;
    /* FreeMiNT separates the unit at the first decimal digit. Bare names
     * select unit zero, and the prefix is compared case insensitively. */
    while (prefix < length && (name[prefix] < '0' || name[prefix] > '9'))
        prefix++;
    if (!prefix)
        return EINVAL;
    for (i = prefix; i < length; i++) {
        if (name[i] < '0' || name[i] > '9')
            return EINVAL;
        unit = unit * 10U + (unsigned)(name[i] - '0');
        if (unit > INT16_MAX)
            return EINVAL;
    }
    while (ptos_xif_next(after, &entry)) {
        after = entry.id;
        if ((unsigned)entry.unit != unit || strlen(entry.name) != prefix ||
            strncasecmp(name, entry.name, prefix))
            continue;
        if (result->id)
            return EINVAL;
        *result = entry;
    }
    return result->id ? E_OK : EFILNF;
}

static LONG write_legacy_config(UWORD command, const PTOS_MINT_IFREQ *interface, PTOS_IP_IF_CONFIG *config)
{
    static const UBYTE zero[4] = {0};
    unsigned bytes;

    config->flags &= PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT;
    if (command == GEMDOS_SIOCSIFFLAGS) {
        if (interface->value.flags & ~(PTOS_MINT_IFF_UP | PTOS_MINT_IFF_BROADCAST | PTOS_MINT_IFF_RUNNING))
            return EOPNOTSUPP;
        if (interface->value.flags & PTOS_MINT_IFF_UP)
            config->flags |= PTOS_IP_IF_UP;
        else
            config->flags &= ~(PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT);
    } else {
        if (interface->value.ipv4.family != PTOS_AF_INET)
            return EAFNOSUPPORT;
        if (command == GEMDOS_SIOCSIFNETMASK) {
            if (!memcmp(config->ipv4, zero, sizeof(zero)))
                return EINVAL;
            memcpy(config->mask, interface->value.ipv4.address, sizeof(config->mask));
        } else {
            memcpy(config->ipv4, interface->value.ipv4.address, sizeof(config->ipv4));
            memset(config->mask, 0, sizeof(config->mask));
            if (!memcmp(config->ipv4, zero, sizeof(zero))) {
                memset(config->gateway, 0, sizeof(config->gateway));
            } else {
                /* Match the initial classful mask installed by SIOCSIFADDR. */
                bytes = config->ipv4[0] < 128 ? 1 : (config->ipv4[0] < 192 ? 2 : 3);
                memset(config->mask, 255, bytes);
            }
        }
    }
    return lwip_xif_configure(PTOS_IP_IF_SET, config);
}

static PTOS_IF_COUNTERS counters_from_interface(const struct ptos_xif_info *info)
{
    return (PTOS_IF_COUNTERS){
        .in_packets = info->in_packets, .in_errors = info->in_errors,
        .out_packets = info->out_packets, .out_errors = info->out_errors,
    };
}

static LONG read_legacy_config(UWORD command, PTOS_MINT_IFREQ *interface, const PTOS_IP_IF_CONFIG *config,
                               const struct ptos_xif_info *info)
{
    static const UBYTE zero[4] = {0};
    UWORD family = interface->value.ipv4.family;
    unsigned i;

    memset(&interface->value, 0, sizeof(interface->value));
    switch (command) {
    case GEMDOS_SIOCGIFFLAGS:
        interface->value.flags = PTOS_MINT_IFF_BROADCAST;
        if (config->flags & PTOS_IP_IF_UP)
            interface->value.flags |= PTOS_MINT_IFF_UP;
        if (config->flags & PTOS_IP_IF_CARRIER)
            interface->value.flags |= PTOS_MINT_IFF_RUNNING;
        return E_OK;
    case GEMDOS_SIOCGIFMTU:
        interface->value.mtu = info->mtu;
        return E_OK;
    case GEMDOS_SIOCGIFSTATS:
        interface->value.statistics = counters_from_interface(info);
        return E_OK;
    case GEMDOS_SIOCGIFHWADDR:
        interface->value.link.family = PTOS_MINT_AF_LINK;
        interface->value.link.type = HWTYPE_ETH;
        interface->value.link.length = sizeof(info->address);
        memcpy(interface->value.link.address, info->address, sizeof(info->address));
        return E_OK;
    default:
        if (family != PTOS_AF_INET)
            return EAFNOSUPPORT;
        if (!memcmp(config->ipv4, zero, sizeof(zero)))
            return EINVAL;
        interface->value.ipv4.family = PTOS_AF_INET;
        if (command == GEMDOS_SIOCGIFNETMASK)
            memcpy(interface->value.ipv4.address, config->mask, sizeof(config->mask));
        else
            memcpy(interface->value.ipv4.address, config->ipv4, sizeof(config->ipv4));
        if (command == GEMDOS_SIOCGIFBRDADDR) {
            for (i = 0; i < sizeof(config->mask); i++)
                interface->value.ipv4.address[i] |= (UBYTE)~config->mask[i];
        }
        return E_OK;
    }
}

struct interface_ioctl {
    UWORD command;
    BOOL legacy, set;
    void *value; /* Kernel-owned XFS staging. */
};

static LONG interface_command(const LWIP_COMMAND_ARGS *args)
{
    const struct interface_ioctl *request = args->context;
    PTOS_MINT_IFREQ *interface = request->value;
    PTOS_IP_IF_CONFIG config = {.version = PTOS_IP_IF_VERSION, .size = sizeof(config)};
    struct ptos_xif_info info = {0};
    LONG error;

    if (request->command == PTOS_IP_IF_STATS) {
        PTOS_IP_IF_STATS_REQUEST *stats = request->value;

        if (stats->version != PTOS_IP_IF_VERSION || stats->size != sizeof(*stats))
            return EINVAL;
        if (!ptos_xif_get(stats->id, &info))
            return EUNDEV;
        stats->counters = counters_from_interface(&info);
        return E_OK;
    }
    if (!request->legacy)
        return lwip_xif_configure(request->command, request->value);
    error = find_legacy_interface(interface, &info);
    if (error != E_OK)
        return error;
    config.id = info.id;
    error = lwip_xif_configure(PTOS_IP_IF_GET, &config);
    if (error != E_OK)
        return error == EUNDEV ? EFILNF : error;
    if (request->set)
        return write_legacy_config(request->command, interface, &config);
    return read_legacy_config(request->command, interface, &config, &info);
}

LONG ip_socket_configure_interface(UWORD command, void *value, ULONG size)
{
    XFS_IOCTL_SPEC spec;
    struct interface_ioctl request = {.command = command, .value = value};
    KPROC_CREDENTIALS credentials;

    if (!interface_spec(command, &spec))
        return EINVFN;
    if (size != spec.size || !value)
        return EINVAL;
    request.legacy = spec.size == sizeof(PTOS_MINT_IFREQ);
    request.set = spec.kind == XFS_IOCTL_IN;
    if (request.set && (!kproc_credentials(run, &credentials) || credentials.user.effective))
        return EACCDN;
    if (!ip_socket_can_wait())
        return EACCDN;
    return lwip_command_call(interface_command, &request);
}
