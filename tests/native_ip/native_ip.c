/* Native IP sockets and interface admission. GPL version 2 or later. */
#include "test.h"
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../include/ip_interface_abi.h"

typedef union {
    struct sockaddr sa;
    PTOS_SOCKADDR_IN v4;
    PTOS_SOCKADDR_IN6 v6;
} IP_ADDRESS;

#define CHECK(expr) ptest_assert_msg((expr), #expr)

void test_native_ip(void);

static void own_address_datagram(long sender, IP_ADDRESS destination, socklen_t size)
{
    POLLFD event = {.events = POLLIN};
    socklen_t length = size;
    char result = 0;
    long receiver = socket(destination.v4.family, SOCK_DGRAM, 0);

    CHECK(receiver >= 0);
    if (receiver < 0)
        return;
    event.fd = receiver;
    CHECK(bind(receiver, &destination.sa, size) == 0);
    CHECK(getsockname(receiver, &destination.sa, &length) == 0 && length == size);
    CHECK(connect(sender, &destination.sa, size) == 0);
    CHECK(send(sender, "L", 1, 0) == 1);
    CHECK(Fpoll_time64(&event, 1, 1000) == 1 && event.revents == POLLIN);
    CHECK(recv(receiver, &result, 1, MSG_DONTWAIT) == 1 && result == 'L');
    close(receiver);
}

static void bound_subnet_datagram(const IP_ADDRESS *source, const IP_ADDRESS *peer, socklen_t size)
{
    long fd = socket(source->v4.family, SOCK_DGRAM, 0);

    CHECK(fd >= 0);
    if (fd < 0)
        return;
    CHECK(bind(fd, &source->sa, size) == 0);
    /* Neighbor discovery can queue this datagram without a listening peer. */
    CHECK(sendto(fd, "S", 1, 0, &peer->sa, size) == 1);
    close(fd);
}

static void mixed_address_stream(const IP_ADDRESS *source, IP_ADDRESS destination, socklen_t size)
{
    POLLFD event = {.events = POLLIN};
    socklen_t length = size;
    IP_ADDRESS peer;
    char payload;
    long result, accepted = -1;
    long listener = socket(destination.v4.family, SOCK_STREAM, 0);
    long client = socket(source->v4.family, SOCK_STREAM, 0);

    CHECK(listener >= 0 && client >= 0);
    if (listener < 0 || client < 0)
        goto done;
    CHECK(bind(listener, &destination.sa, size) == 0);
    CHECK(listen(listener, 1) == 0);
    CHECK(getsockname(listener, &destination.sa, &length) == 0 && length == size);
    CHECK(bind(client, &source->sa, size) == 0);
    CHECK(Fcntl(client, O_NONBLOCK, F_SETFL) == 0);
    result = connect(client, &destination.sa, size);
    CHECK(result == 0 || (result == -1 && errno == EINPROGRESS));

    event.fd = listener;
    if (Fpoll_time64(&event, 1, 1000) != 1 || event.revents != POLLIN) {
        ptest_assert_msg(0, "mixed loopback and Ethernet addresses did not complete the local handshake");
        goto done;
    }
    length = sizeof(peer);
    accepted = accept(listener, &peer.sa, &length);
    CHECK(accepted >= 0);
    if (accepted < 0)
        goto done;
    if (source->v4.family == PTOS_AF_INET6 && source->v6.scope) {
        CHECK(length == sizeof(peer.v6) && peer.v6.scope == source->v6.scope &&
              !memcmp(peer.v6.address, source->v6.address, sizeof(peer.v6.address)));
        length = sizeof(peer);
        CHECK(getpeername(client, &peer.sa, &length) == 0 && length == sizeof(peer.v6) &&
              peer.v6.scope == destination.v6.scope &&
              !memcmp(peer.v6.address, destination.v6.address, sizeof(peer.v6.address)));
    }
    CHECK(send(accepted, "S", 1, 0) == 1);
    event.fd = client;
    CHECK(Fpoll_time64(&event, 1, 1000) == 1 && event.revents == POLLIN);
    CHECK(recv(client, &payload, 1, MSG_DONTWAIT) == 1 && payload == 'S');
done:
    if (accepted >= 0)
        close(accepted);
    if (client >= 0)
        close(client);
    if (listener >= 0)
        close(listener);
}

static int ipv6_ready(long fd, PTOS_IP_IF_CONFIG *info)
{
    unsigned attempts;

    for (attempts = 0; attempts < 40; attempts++) {
        if (Fcntl(fd, (long)info, PTOS_IP_IF_GET) == 0 &&
            (info->flags & PTOS_IP_IF_IPV6_READY))
            return 1;
        Fpoll_time64(NULL, 0, 100);
    }
    return 0;
}

static void scoped_ipv6(long control, ULONG first, ULONG second)
{
    PTOS_IP_IF_CONFIG info = {.version = PTOS_IP_IF_VERSION, .size = sizeof(info), .id = first};
    IP_ADDRESS local = {.v6 = {.family = PTOS_AF_INET6, .scope = first}};
    IP_ADDRESS wrong, peer = {0}, name;
    POLLFD ready = {.events = POLLIN};
    socklen_t length;
    char data;
    long receiver = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);
    long sender = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);

    CHECK(receiver >= 0 && sender >= 0);
    if (receiver < 0 || sender < 0)
        goto done;
    if (Fcntl(control, (long)&info, PTOS_IP_IF_GET) != 0 || info.link_local[0] != 0xfe) {
        ptest_assert_msg(0, "missing link-local configuration");
        goto done;
    }
    memcpy(local.v6.address, info.link_local, sizeof(local.v6.address));
    wrong = local;
    wrong.v6.scope = 0;
    CHECK(bind(receiver, &wrong.sa, sizeof(wrong.v6)) == -1 && errno == EINVAL);
    wrong.v6.scope = second;
    CHECK(bind(receiver, &wrong.sa, sizeof(wrong.v6)) == -1 && errno == EACCES);
    wrong.v6.scope = 0xffffffffUL;
    CHECK(bind(receiver, &wrong.sa, sizeof(wrong.v6)) == -1 && errno == EACCES);
    wrong.v6.scope = first;
    memcpy(wrong.v6.address, info.ipv6, sizeof(wrong.v6.address));
    CHECK(bind(receiver, &wrong.sa, sizeof(wrong.v6)) == -1 && errno == EINVAL);

    CHECK(bind(receiver, &local.sa, sizeof(local.v6)) == 0);
    length = sizeof(peer);
    CHECK(getsockname(receiver, &peer.sa, &length) == 0 && length == sizeof(peer.v6) &&
          peer.v6.scope == first);
    if (length != sizeof(peer.v6) || peer.v6.scope != first)
        goto done;

    CHECK(bind(sender, &local.sa, sizeof(local.v6)) == 0);
    wrong = peer;
    wrong.v6.scope = second;
    CHECK(connect(sender, &wrong.sa, sizeof(wrong.v6)) == -1 && errno == EACCES);
    CHECK(sendto(sender, "S", 1, MSG_DONTWAIT, &wrong.sa, sizeof(wrong.v6)) == -1 && errno == EACCES);
    wrong = (IP_ADDRESS){.v6 = {.family = PTOS_AF_INET6, .port = {0, 9}, .address = {[15] = 1}}};
    CHECK(connect(sender, &wrong.sa, sizeof(wrong.v6)) == -1 && errno == EACCES);
    CHECK(connect(sender, &peer.sa, sizeof(peer.v6)) == 0);
    length = sizeof(name);
    CHECK(getpeername(sender, &name.sa, &length) == 0 && length == sizeof(name.v6) &&
          !memcmp(&name.v6, &peer.v6, sizeof(name.v6)));
    CHECK(send(sender, "S", 1, 0) == 1);
    ready.fd = receiver;
    CHECK(Fpoll_time64(&ready, 1, 1000) == 1 && ready.revents == POLLIN);
    length = sizeof(name);
    CHECK(recvfrom(receiver, &data, 1, MSG_DONTWAIT, &name.sa, &length) == 1 && data == 'S' &&
          length == sizeof(name.v6) && name.v6.scope == first &&
          !memcmp(name.v6.address, local.v6.address, sizeof(name.v6.address)));

    mixed_address_stream(&local, local, sizeof(local.v6));
done:
    if (sender >= 0)
        close(sender);
    if (receiver >= 0)
        close(receiver);
}

void test_native_ip(void)
{
    static const IP_ADDRESS peer4 = {
        .v4 = {.family = PTOS_AF_INET, .port = {0, 9}, .address = {192, 0, 2, 2}},
    };
    static const IP_ADDRESS peer6 = {
        .v6 = {.family = PTOS_AF_INET6, .port = {0, 9}, .address = {0x20, 1, 0x0d, 0xb8, [15] = 2}},
    };
    static const IP_ADDRESS broadcast4 = {
        .v4 = {.family = PTOS_AF_INET, .port = {0, 9}, .address = {192, 0, 2, 255}},
    };
    static const IP_ADDRESS mapped_broadcast = {
        .v6 = {.family = PTOS_AF_INET6, .port = {0, 9},
               .address = {[10] = 0xff, [11] = 0xff, 192, 0, 2, 255}},
    };
    static const IP_ADDRESS multicast6 = {
        .v6 = {.family = PTOS_AF_INET6, .port = {0, 9}, .address = {0xff, 0x0e, [15] = 1}},
    };
    static const IP_ADDRESS mapped_any = {
        .v6 = {.family = PTOS_AF_INET6, .port = {0, 9}, .address = {[10] = 0xff, [11] = 0xff}},
    };
    PTOS_IP_IF_CONFIG info = {.version = PTOS_IP_IF_VERSION, .size = sizeof(info)};
    PTOS_IP_IF_CONFIG config = {
        .version = PTOS_IP_IF_VERSION, .size = sizeof(config), .flags = PTOS_IP_IF_UP,
        .ipv4 = {192, 0, 2, 1}, .mask = {255, 255, 255, 0},
        .ipv6 = {0x20, 1, 0x0d, 0xb8, [15] = 1},
    };
    PTOS_IP_IF_CONFIG other;
    IP_ADDRESS local = {0}, own = {0}, source = {0};
    long bound;
    socklen_t length;
    long udp4 = socket(AF_INET, SOCK_DGRAM, 0);
    long udp6 = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);

    ptest_begin("native IP interface admission");
    CHECK(udp4 >= 0 && udp6 >= 0);
    if (udp4 < 0 || udp6 < 0)
        goto done;
    CHECK(bind(udp4, &peer4.sa, sizeof(peer4.v4)) == -1 && errno == EACCES);
    CHECK(connect(udp6, &mapped_any.sa, sizeof(mapped_any.v6)) == -1 && errno == EINVAL);
    CHECK(sendto(udp6, "L", 1, MSG_DONTWAIT, &mapped_any.sa, sizeof(mapped_any.v6)) == -1 && errno == EINVAL);
    if (Fcntl(udp4, (long)&info, PTOS_IP_IF_NEXT) != 0) {
        ptest_assert_msg(0, "expected a seeded virtio Ethernet interface");
        goto done;
    }
    CHECK(!strcmp(info.name, "vnet") && info.unit == 0 && info.id != 0);
    CHECK(info.flags == PTOS_IP_IF_CARRIER && !info.ipv4[0] && !info.ipv6[0]);
    config.id = info.id;
    if (Fcntl(udp4, (long)&config, PTOS_IP_IF_SET) != 0) {
        ptest_assert_msg(0, "could not configure Ethernet");
        goto done;
    }
    CHECK(ipv6_ready(udp6, &info));
    CHECK((info.flags & (PTOS_IP_IF_UP | PTOS_IP_IF_CARRIER | PTOS_IP_IF_IPV6_READY)) ==
          (PTOS_IP_IF_UP | PTOS_IP_IF_CARRIER | PTOS_IP_IF_IPV6_READY));
    CHECK(connect(udp4, &peer4.sa, sizeof(peer4.v4)) == 0);
    length = sizeof(local);
    CHECK(getsockname(udp4, &local.sa, &length) == 0 && length == sizeof(local.v4) &&
          local.v4.family == AF_INET && local.v4.port[0] >= 192 &&
          !memcmp(local.v4.address, config.ipv4, sizeof(config.ipv4)));
    CHECK(sendto(udp4, "B", 1, MSG_DONTWAIT, &broadcast4.sa, sizeof(broadcast4.v4)) == -1 &&
          errno == EINVAL);
    CHECK(sendto(udp6, "B", 1, MSG_DONTWAIT, &mapped_broadcast.sa, sizeof(mapped_broadcast.v6)) == -1 &&
          errno == EINVAL);
    bound = socket(PTOS_AF_INET6, SOCK_STREAM, 0);
    CHECK(bound >= 0);
    if (bound >= 0) {
        CHECK(connect(bound, &mapped_broadcast.sa, sizeof(mapped_broadcast.v6)) == -1 && errno == EINVAL);
        CHECK(connect(bound, &multicast6.sa, sizeof(multicast6.v6)) == -1 && errno == EINVAL);
        close(bound);
    }
    CHECK(connect(udp6, &peer6.sa, sizeof(peer6.v6)) == 0);
    length = sizeof(local);
    CHECK(getsockname(udp6, &local.sa, &length) == 0 && length == sizeof(local.v6) &&
          local.v6.family == PTOS_AF_INET6 && local.v6.port[0] >= 192 &&
          !memcmp(local.v6.address, config.ipv6, sizeof(config.ipv6)));
    /* Bring a second interface with the same prefixes up later. Its
     * subnet route can otherwise hide the first interface's exact address. */
    if (Fcntl(udp4, (long)&info, PTOS_IP_IF_NEXT) != 0) {
        ptest_assert_msg(0, "expected a second virtio Ethernet interface");
        goto clear_first;
    }
    CHECK(!strcmp(info.name, "vnet") && info.unit == 1 && info.flags == PTOS_IP_IF_CARRIER);
    other = config;
    other.id = info.id;
    other.ipv4[3] = other.ipv6[15] = 3;
    CHECK(Fcntl(udp4, (long)&other, PTOS_IP_IF_SET) == 0);
    CHECK(ipv6_ready(udp6, &info));

    own.v4.family = source.v4.family = AF_INET;
    memcpy(own.v4.address, config.ipv4, sizeof(config.ipv4));
    memcpy(source.v4.address, other.ipv4, sizeof(other.ipv4));
    bound_subnet_datagram(&own, &peer4, sizeof(own.v4));
    own_address_datagram(udp4, own, sizeof(own.v4));
    bound = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(bound >= 0);
    if (bound >= 0) {
        CHECK(bind(bound, &source.sa, sizeof(source.v4)) == 0);
        own_address_datagram(bound, own, sizeof(own.v4));
        close(bound);
    }

    source = (IP_ADDRESS){.v4 = {.family = AF_INET, .address = {127, 0, 0, 1}}};
    mixed_address_stream(&source, own, sizeof(own.v4));

    own = source = (IP_ADDRESS){.v6 = {.family = PTOS_AF_INET6}};
    memcpy(own.v6.address, config.ipv6, sizeof(config.ipv6));
    memcpy(source.v6.address, other.ipv6, sizeof(other.ipv6));
    bound_subnet_datagram(&own, &peer6, sizeof(own.v6));
    own_address_datagram(udp6, own, sizeof(own.v6));
    bound = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);
    CHECK(bound >= 0);
    if (bound >= 0) {
        CHECK(bind(bound, &source.sa, sizeof(source.v6)) == 0);
        own_address_datagram(bound, own, sizeof(own.v6));
        close(bound);
    }

    source = (IP_ADDRESS){.v6 = {.family = PTOS_AF_INET6, .address = {[15] = 1}}};
    mixed_address_stream(&source, own, sizeof(own.v6));

    scoped_ipv6(udp4, config.id, other.id);

    other = (PTOS_IP_IF_CONFIG){.version = PTOS_IP_IF_VERSION, .size = sizeof(other), .id = other.id};
    CHECK(Fcntl(udp4, (long)&other, PTOS_IP_IF_SET) == 0);
clear_first:
    config = (PTOS_IP_IF_CONFIG){.version = PTOS_IP_IF_VERSION, .size = sizeof(config), .id = config.id};
    CHECK(Fcntl(udp4, (long)&config, PTOS_IP_IF_SET) == 0);
done:
    if (udp4 >= 0)
        close(udp4);
    if (udp6 >= 0)
        close(udp6);
    ptest_pass();
}
