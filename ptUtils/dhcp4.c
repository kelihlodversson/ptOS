/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <arpa/inet.h>
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include "dhcp4.h"

#define BOOTP_XID      4
#define BOOTP_SECS     8
#define BOOTP_FLAGS   10
#define BOOTP_CIADDR  12
#define BOOTP_YIADDR  16
#define BOOTP_CHADDR  28
#define BOOTP_SNAME   44
#define BOOTP_FILE   108
#define BOOTP_COOKIE 236
#define DHCP_OPTIONS 240
#define DHCP_MIN_SEND 300
#define DHCP_MAX_REPLY 1200
#define DHCP_MAC_SIZE 6

#define DHCP_DISCOVER 1
#define DHCP_OFFER    2
#define DHCP_REQUEST  3
#define DHCP_ACK      5
#define DHCP_NAK      6
#define DHCP_RELEASE  7
#define DHCP_DECLINED -1

#define OPT_MASK       1
#define OPT_ROUTER     3
#define OPT_ADDRESS   50
#define OPT_LEASE     51
#define OPT_OVERLOAD  52
#define OPT_TYPE      53
#define OPT_SERVER    54
#define OPT_WANT      55
#define OPT_MAX_SIZE  57
#define OPT_RENEW     58
#define OPT_REBIND    59
#define OPT_CLIENT    61
#define OPT_END      255

typedef struct {
    uint32_t address, mask, router, server, lease, renew, rebind;
    unsigned type;
    unsigned present;
} DHCP_REPLY;

#define HAS_MASK   0x01U
#define HAS_ROUTER 0x02U
#define HAS_SERVER 0x04U
#define HAS_LEASE  0x08U
#define HAS_RENEW  0x10U
#define HAS_REBIND 0x20U

static const unsigned char cookie[] = {99, 130, 83, 99};
static volatile sig_atomic_t stopping;

typedef struct {
    long fd;
    ULONG id;
    unsigned char mac[DHCP_MAC_SIZE];
    uint32_t xid;
    int64_t started;
} DHCP_CLIENT;

static void stop_client(int signal_number)
{
    (void)signal_number;
    stopping = 1;
}

static void install_stop_signals(void)
{
    const struct sigaction action = {.sa_handler = stop_client};
    sigset_t mask;

    sigemptyset(&mask);
    if (sigaction(SIGINT, &action, NULL) == 0)
        sigaddset(&mask, SIGINT);
    if (sigaction(SIGTERM, &action, NULL) == 0)
        sigaddset(&mask, SIGTERM);
    if (mask)
        (void)sigprocmask(SIG_UNBLOCK, &mask, NULL);
}

static uint32_t get32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(unsigned char *p, uint32_t value)
{
    p[0] = value >> 24;
    p[1] = value >> 16;
    p[2] = value >> 8;
    p[3] = value;
}

static int64_t now_ms(void)
{
    struct timespec time;

    return clock_gettime(CLOCK_MONOTONIC, &time) == 0 ?
           (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000 : -1;
}

static int ipv4_unicast(uint32_t address)
{
    unsigned first = address >> 24;

    return first && first != 127 && first < 224;
}

static int usable_lease(const DHCP_REPLY *reply)
{
    uint32_t hosts = ~reply->mask, host = reply->address & hosts;

    return ipv4_unicast(reply->address) && reply->mask && !(hosts & (hosts + 1U)) &&
           (!hosts || (host && host != hosts)) &&
           (!reply->router || (ipv4_unicast(reply->router) && reply->router != reply->address &&
            (reply->router & reply->mask) == (reply->address & reply->mask) &&
            (reply->router & hosts) && (reply->router & hosts) != hosts));
}

static int lease_has_time(const DHCP_REPLY *lease, int64_t requested, int64_t now)
{
    return lease->lease == UINT32_MAX || now - requested < (int64_t)lease->lease * 1000;
}

static int unique32(DHCP_REPLY *reply, unsigned flag, uint32_t *field, uint32_t value)
{
    if ((reply->present & flag) && *field != value)
        return 0;
    *field = value;
    reply->present |= flag;
    return 1;
}

static int read_option(DHCP_REPLY *reply, const DHCP_CLIENT *client,
                       unsigned option, const unsigned char *value, unsigned length)
{
    switch (option) {
    case OPT_TYPE:
        if (length != 1 || !value[0] || (reply->type && reply->type != value[0]))
            return 0;
        reply->type = value[0];
        return 1;
    case OPT_MASK:
        return length == 4 && unique32(reply, HAS_MASK, &reply->mask, get32(value));
    case OPT_ROUTER:
        return length && !(length % 4) && unique32(reply, HAS_ROUTER, &reply->router, get32(value));
    case OPT_SERVER:
        return length == 4 && unique32(reply, HAS_SERVER, &reply->server, get32(value));
    case OPT_LEASE:
        return length == 4 && unique32(reply, HAS_LEASE, &reply->lease, get32(value));
    case OPT_RENEW:
        return length == 4 && unique32(reply, HAS_RENEW, &reply->renew, get32(value));
    case OPT_REBIND:
        return length == 4 && unique32(reply, HAS_REBIND, &reply->rebind, get32(value));
    case OPT_CLIENT:
        return length == DHCP_MAC_SIZE + 1 && value[0] == 1 && !memcmp(value + 1, client->mac, DHCP_MAC_SIZE);
    default:
        return 1;
    }
}

static int parse_options(const DHCP_CLIENT *client, const unsigned char *data,
                         unsigned length, DHCP_REPLY *reply, unsigned *overload)
{
    unsigned cursor = 0;

    while (cursor < length) {
        unsigned option = data[cursor++], size;

        if (option == OPT_END)
            return 1;
        if (!option)
            continue;
        if (cursor == length)
            return 0;
        size = data[cursor++];
        if (size > length - cursor)
            return 0;
        if (option == OPT_OVERLOAD) {
            if (!overload || size != 1 || data[cursor] < 1 || data[cursor] > 3 ||
                (*overload && *overload != data[cursor]))
                return 0;
            *overload = data[cursor];
        } else if (!read_option(reply, client, option, data + cursor, size)) {
            return 0;
        }
        cursor += size;
    }
    return 0;
}

static int parse_reply(const DHCP_CLIENT *client, const unsigned char *packet,
                       unsigned length, DHCP_REPLY *reply)
{
    unsigned overload = 0;

    if (length < DHCP_OPTIONS || packet[0] != 2 || packet[1] != 1 || packet[2] != DHCP_MAC_SIZE ||
        get32(packet + BOOTP_XID) != client->xid || memcmp(packet + BOOTP_CHADDR, client->mac, DHCP_MAC_SIZE) ||
        memcmp(packet + BOOTP_COOKIE, cookie, sizeof(cookie)))
        return 0;
    memset(reply, 0, sizeof(*reply));
    reply->address = get32(packet + BOOTP_YIADDR);
    return parse_options(client, packet + DHCP_OPTIONS, length - DHCP_OPTIONS, reply, &overload) &&
           (!(overload & 1) || parse_options(client, packet + BOOTP_FILE, BOOTP_COOKIE - BOOTP_FILE, reply, NULL)) &&
           (!(overload & 2) || parse_options(client, packet + BOOTP_SNAME, BOOTP_FILE - BOOTP_SNAME, reply, NULL)) &&
           reply->type && ipv4_unicast(reply->server);
}

static unsigned char *add_option(unsigned char *next, unsigned type, unsigned size, const void *value)
{
    *next++ = type;
    *next++ = size;
    memcpy(next, value, size);
    return next + size;
}

static unsigned char *add_long_option(unsigned char *next, unsigned type, uint32_t value)
{
    unsigned char bytes[4];

    put32(bytes, value);
    return add_option(next, type, sizeof(bytes), bytes);
}

static int send_request(const DHCP_CLIENT *client, unsigned char type, uint32_t remote,
                        uint32_t current, const DHCP_REPLY *selected, int64_t now)
{
    static const unsigned char wanted[] = {OPT_MASK, OPT_ROUTER, OPT_LEASE, OPT_RENEW, OPT_REBIND};
    static const unsigned char max_reply[] = {2, 64}; /* Minimum DHCP message size: 576 bytes. */
    struct sockaddr_in server = {.sin_family = AF_INET, .sin_port = htons(PTOS_DHCP4_SERVER_PORT)};
    unsigned char packet[DHCP_MIN_SEND] = {1, 1, DHCP_MAC_SIZE};
    unsigned char identity[1 + DHCP_MAC_SIZE] = {1};
    unsigned char *next = packet + DHCP_OPTIONS;
    int64_t elapsed = (now - client->started) / 1000;
    long written;

    if (elapsed > UINT16_MAX)
        elapsed = UINT16_MAX;
    packet[BOOTP_SECS] = elapsed >> 8;
    packet[BOOTP_SECS + 1] = elapsed;
    if (!current)
        packet[BOOTP_FLAGS] = 128; /* The client may not receive unicast before binding. */
    put32(packet + BOOTP_XID, client->xid);
    put32(packet + BOOTP_CIADDR, current);
    memcpy(packet + BOOTP_CHADDR, client->mac, DHCP_MAC_SIZE);
    memcpy(packet + BOOTP_COOKIE, cookie, sizeof(cookie));
    memcpy(identity + 1, client->mac, DHCP_MAC_SIZE);
    next = add_option(next, OPT_TYPE, 1, &type);
    next = add_option(next, OPT_CLIENT, sizeof(identity), identity);
    if (type != DHCP_RELEASE) {
        next = add_option(next, OPT_WANT, sizeof(wanted), wanted);
        next = add_option(next, OPT_MAX_SIZE, sizeof(max_reply), max_reply);
    }
    if (selected) {
        next = add_long_option(next, OPT_SERVER, selected->server);
        if (type == DHCP_REQUEST)
            next = add_long_option(next, OPT_ADDRESS, selected->address);
    }
    *next = OPT_END;
    server.sin_addr.s_addr = htonl(remote);
    written = sendto(client->fd, packet, sizeof(packet), 0, (struct sockaddr *)&server, sizeof(server));
    return written == sizeof(packet) ? 0 : (written < 0 ? errno : EIO);
}

/* Return zero on a reply or a deadline, with type zero at a deadline. */
static int wait_reply(const DHCP_CLIENT *client, uint32_t server, uint32_t address,
                      int selecting, int64_t deadline, DHCP_REPLY *reply)
{
    POLLFD poll = {.fd = client->fd, .events = POLLIN};
    unsigned char packet[DHCP_MAX_REPLY];
    unsigned wanted = address ? DHCP_ACK : DHCP_OFFER;

    reply->type = 0;
    while (!stopping) {
        int64_t now = now_ms();
        long length;
        DHCP_REPLY candidate;

        if (now < 0)
            return errno;
        if (now >= deadline)
            return 0;
        length = Fpoll_time64(&poll, 1, deadline - now);
        if (length == -EINTR)
            continue;
        if (length < 0)
            return -length;
        if (poll.revents & (POLLERR | POLLHUP | POLLNVAL))
            return ENODEV;
        if (!(poll.revents & POLLIN))
            continue;
        length = recv(client->fd, packet, sizeof(packet), MSG_DONTWAIT | MSG_TRUNC);
        if (length < 0 && errno != EAGAIN && errno != EINTR)
            return errno;
        if (length <= 0 || length > (long)sizeof(packet) || !parse_reply(client, packet, length, &candidate) ||
            (server && candidate.server != server))
            continue;
        now = now_ms();
        if (now < 0)
            return errno;
        if (now >= deadline)
            return 0;
        if (wanted == DHCP_ACK && candidate.type == DHCP_NAK) {
            *reply = candidate;
            return 0;
        }
        if (candidate.type != wanted || !candidate.lease ||
            (wanted == DHCP_OFFER && !ipv4_unicast(candidate.address)) ||
            (wanted == DHCP_ACK && (candidate.address || selecting) && candidate.address != address))
            continue;
        *reply = candidate;
        return 0;
    }
    return EINTR;
}

static int set_socket(DHCP_CLIENT *client, unsigned flags)
{
    PTOS_DHCP4_SOCKET request = {.version = PTOS_IP_IF_VERSION, .size = sizeof(request),
                                 .id = client->id, .flags = flags};
    long rc = Fcntl(client->fd, (long)&request, PTOS_IP_DHCP4_SOCKET);

    if (rc < 0)
        return -rc;
    client->xid = request.xid;
    return 0;
}

static int pause_until(int64_t deadline)
{
    while (!stopping) {
        int64_t now = now_ms(), remaining;
        long rc;

        if (now < 0)
            return errno;
        remaining = deadline - now;
        if (remaining <= 0)
            return 0;
        rc = Fpoll_time64(NULL, 0, remaining > 60000 ? 60000 : remaining);
        if (rc < 0 && rc != -EINTR)
            return -rc;
    }
    return EINTR;
}

static int exchange_bootstrap(DHCP_CLIENT *client, const DHCP_REPLY *selected, DHCP_REPLY *reply,
                              unsigned timeout, int64_t *request_time)
{
    int64_t now = now_ms();
    int error;

    if (now < 0)
        return errno;
    reply->type = 0;
    error = send_request(client, selected ? DHCP_REQUEST : DHCP_DISCOVER, UINT32_MAX, 0, selected, now);
    if (error == EAGAIN || error == EINTR)
        return pause_until(now + timeout);
    if (error)
        return error;
    if (request_time)
        *request_time = now;
    return wait_reply(client, selected ? selected->server : 0, selected ? selected->address : 0,
                      selected != NULL, now + timeout, reply);
}

static int acquire(DHCP_CLIENT *client, DHCP_REPLY *offer, DHCP_REPLY *reply, int64_t *request_time)
{
    unsigned attempt;

    for (attempt = 0; attempt < 4 && !stopping; attempt++) {
        unsigned timeout;
        int error;

        /* Restart discovery after a selecting timeout. Each ACK identifies
         * exactly one selecting REQUEST and therefore one start time. */
        if (attempt && (error = set_socket(client, 0)) != 0)
            return error;
        timeout = (3000U << attempt) + ((client->xid >> (8 * attempt)) & 255U);
        error = exchange_bootstrap(client, NULL, offer, timeout, NULL);
        if (error)
            return error;
        if (!offer->type)
            continue;
        error = exchange_bootstrap(client, offer, reply, timeout, request_time);
        if (error || reply->type)
            return error;
    }
    return stopping ? EINTR : ETIMEDOUT;
}

static void inherit_options(DHCP_REPLY *reply, const DHCP_REPLY *previous)
{
    if (!reply->address)
        reply->address = previous->address;
    if (reply->server == previous->server) {
        if (!(reply->present & HAS_MASK))
            reply->mask = previous->mask;
        if (!(reply->present & HAS_ROUTER))
            reply->router = previous->router;
    }
}

static int read_config(const DHCP_CLIENT *client, PTOS_IP_IF_CONFIG *config)
{
    long rc;

    *config = (PTOS_IP_IF_CONFIG){.version = PTOS_IP_IF_VERSION, .size = sizeof(*config), .id = client->id};
    rc = Fcntl(client->fd, (long)config, PTOS_IP_IF_GET);
    return rc < 0 ? -rc : 0;
}

static int write_config(const DHCP_CLIENT *client, PTOS_IP_IF_CONFIG *config)
{
    long rc;

    config->flags &= PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT;
    rc = Fcntl(client->fd, (long)config, PTOS_IP_IF_SET);
    return rc < 0 ? -rc : 0;
}

static int same_ipv4(const PTOS_IP_IF_CONFIG *config, const DHCP_REPLY *lease)
{
    return get32(config->ipv4) == lease->address && get32(config->mask) == lease->mask &&
           get32(config->gateway) == lease->router;
}

static int apply_lease(const DHCP_CLIENT *client, const DHCP_REPLY *previous,
                       const DHCP_REPLY *lease, int *owns_default)
{
    PTOS_IP_IF_CONFIG config;
    int error = read_config(client, &config), owns;

    if (error)
        return error;
    if (!(config.flags & PTOS_IP_IF_UP) || !same_ipv4(&config, previous))
        return EBUSY;
    owns = *owns_default && (config.flags & PTOS_IP_IF_DEFAULT);
    if ((!previous->type || !previous->router) && lease->router && !(config.flags & PTOS_IP_IF_DEFAULT)) {
        config.flags |= PTOS_IP_IF_DEFAULT;
        owns = 1;
    } else if (!lease->router && owns) {
        config.flags &= ~PTOS_IP_IF_DEFAULT;
        owns = 0;
    }
    put32(config.ipv4, lease->address);
    put32(config.mask, lease->mask);
    put32(config.gateway, lease->router);
    error = write_config(client, &config);
    if (!error)
        *owns_default = owns;
    return error;
}

static int withdraw_lease(const DHCP_CLIENT *client, const DHCP_REPLY *lease, int owns_default)
{
    PTOS_IP_IF_CONFIG config;
    int error = read_config(client, &config);

    if (error == ENODEV || (!error && !same_ipv4(&config, lease)))
        return 0;
    if (error)
        return error;
    memset(config.ipv4, 0, sizeof(config.ipv4));
    memset(config.mask, 0, sizeof(config.mask));
    memset(config.gateway, 0, sizeof(config.gateway));
    if (owns_default)
        config.flags &= ~PTOS_IP_IF_DEFAULT;
    return write_config(client, &config);
}

static int renew_lease(DHCP_CLIENT *client, const DHCP_REPLY *lease, int64_t obtained,
                       DHCP_REPLY *reply, int64_t *request_time)
{
    int64_t span = (int64_t)lease->lease * 1000;
    int64_t t1 = (int64_t)lease->renew * 1000, t2 = (int64_t)lease->rebind * 1000;
    int error;

    if (lease->lease == UINT32_MAX)
        return pause_until(INT64_MAX);
    if (!t2 || t2 >= span)
        t2 = span * 7 / 8;
    if (!t1 || t1 >= t2)
        t1 = t2 > span / 2 ? span / 2 : t2 / 2;
    error = pause_until(obtained + t1);
    if (error)
        return error;
    client->started = now_ms();
    if (client->started < 0)
        return errno;
    while (!stopping) {
        PTOS_IP_IF_CONFIG config;
        int64_t now = now_ms(), until, gap;
        uint32_t server;

        if (now < 0)
            return errno;
        if (now >= obtained + span)
            return ETIMEDOUT;
        error = read_config(client, &config);
        if (error)
            return error;
        if (!(config.flags & PTOS_IP_IF_UP) || !same_ipv4(&config, lease))
            return EBUSY;
        /* Select a new transaction for each renewal or rebind attempt. */
        error = set_socket(client, PTOS_DHCP4_CONFIGURED);
        if (error)
            return error;
        server = now < obtained + t2 ? lease->server : 0;
        until = obtained + (server ? t2 : span);
        gap = (until - now) / 2;
        if (gap < 1000)
            gap = 1000;
        if (gap > 60000)
            gap = 60000;
        if (now + gap < until)
            until = now + gap;
        error = send_request(client, DHCP_REQUEST, server ? server : UINT32_MAX, lease->address, NULL, now);
        if (error && error != EAGAIN && error != EINTR && error != EACCES)
            return error;
        if (error) {
            error = pause_until(until);
            if (error)
                return error;
            continue;
        }
        *request_time = now;
        error = wait_reply(client, server, lease->address, 0, until, reply);
        if (error)
            return error;
        if (reply->type == DHCP_NAK)
            return DHCP_DECLINED;
        if (reply->type == DHCP_ACK) {
            inherit_options(reply, lease);
            now = now_ms();
            if (now < 0)
                return errno;
            if (now >= obtained + span)
                return ETIMEDOUT;
            if (usable_lease(reply) && lease_has_time(reply, *request_time, now))
                return 0;
            error = pause_until(until);
            if (error)
                return error;
        }
    }
    return EINTR;
}

static void print_lease(const char *name, const DHCP_REPLY *lease, const char *state)
{
    char address[INET_ADDRSTRLEN];
    struct in_addr binary = {.s_addr = htonl(lease->address)};

    printf("netcfg: %s DHCP %s %s\n", name, state, inet_ntop(AF_INET, &binary, address, sizeof(address)));
    fflush(stdout);
}

int netcfg_dhcp4(long fd, const PTOS_IP_IF_CONFIG *initial, const char *name)
{
    DHCP_CLIENT client = {.fd = fd, .id = initial->id};
    PTOS_MINT_IFREQ link = {0};
    PTOS_IP_IF_CONFIG config = *initial;
    DHCP_REPLY original = {.address = get32(initial->ipv4), .mask = get32(initial->mask),
                           .router = get32(initial->gateway)};
    DHCP_REPLY offer, lease, renewed;
    int64_t obtained, now;
    int error, cleanup, owns_default = 0, raised = 0;
    const char *operation = "open DHCPv4 socket";
    long rc;

    strncpy(link.name, name, sizeof(link.name) - 1);
    rc = Fcntl(fd, (long)&link, GEMDOS_SIOCGIFHWADDR);
    if (rc < 0 || link.value.link.family != PTOS_MINT_AF_LINK || link.value.link.length != sizeof(client.mac)) {
        error = rc < 0 ? -rc : EINVAL;
        goto failed;
    }
    memcpy(client.mac, link.value.link.address, sizeof(client.mac));
    error = set_socket(&client, 0);
    if (error)
        goto failed;
    client.started = now_ms();
    if (client.started < 0) {
        error = errno;
        goto failed;
    }
    install_stop_signals();
    if (stopping)
        return EXIT_SUCCESS;
    if (!(config.flags & PTOS_IP_IF_UP)) {
        config.flags |= PTOS_IP_IF_UP;
        operation = "raise DHCPv4 interface";
        error = write_config(&client, &config);
        if (error)
            goto failed;
        raised = 1;
    }
    operation = "acquire DHCPv4 lease";
    error = acquire(&client, &offer, &lease, &obtained);
    if (!error && stopping)
        error = EINTR;
    if (!error) {
        inherit_options(&lease, &offer);
        if (lease.type == DHCP_NAK)
            error = DHCP_DECLINED;
        else if (!usable_lease(&lease))
            error = EINVAL;
    }
    if (!error) {
        now = now_ms();
        if (now < 0)
            error = errno;
        else if (!lease_has_time(&lease, obtained, now))
            error = ETIMEDOUT;
    }
    if (!error) {
        operation = "apply DHCPv4 lease";
        error = apply_lease(&client, &original, &lease, &owns_default);
    }
    if (error) {
        if (raised && !read_config(&client, &config) && same_ipv4(&config, &original)) {
            config.flags &= ~(PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT);
            (void)write_config(&client, &config);
        }
        goto failed;
    }
    print_lease(name, &lease, "bound");
    operation = "manage DHCPv4 lease";
    for (;;) {
        error = renew_lease(&client, &lease, obtained, &renewed, &obtained);
        if (error)
            break;
        error = apply_lease(&client, &lease, &renewed, &owns_default);
        if (error)
            break;
        lease = renewed;
        print_lease(name, &lease, "renewed");
    }
    if (error == ETIMEDOUT)
        print_lease(name, &lease, "expired");
    if (stopping && !read_config(&client, &config) && same_ipv4(&config, &lease) &&
        !set_socket(&client, PTOS_DHCP4_CONFIGURED))
        (void)send_request(&client, DHCP_RELEASE, lease.server, lease.address, &lease, client.started);
    cleanup = withdraw_lease(&client, &lease, owns_default);
    if (cleanup) {
        fprintf(stderr, "netcfg: withdraw DHCPv4 lease: %s (%d)\n", strerror(cleanup), cleanup);
        return EXIT_FAILURE;
    }
failed:
    if (error == EINTR && stopping)
        return EXIT_SUCCESS;
    if (error == DHCP_DECLINED)
        fputs("netcfg: DHCPv4 server declined the lease\n", stderr);
    else
        fprintf(stderr, "netcfg: %s: %s (%d)\n", operation, strerror(error), error);
    return EXIT_FAILURE;
}
