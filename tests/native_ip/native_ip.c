/* Native IP sockets and interface admission. GPL version 2 or later. */
#include "test.h"
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/poll.h>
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

void test_native_ip(void)
{
    static const IP_ADDRESS peer4 = {
        .v4 = {.family = PTOS_AF_INET, .port = {0, 9}, .address = {192, 0, 2, 2}},
    };
    static const IP_ADDRESS peer6 = {
        .v6 = {.family = PTOS_AF_INET6, .port = {0, 9}, .address = {0x20, 1, 0x0d, 0xb8, [15] = 2}},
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
    IP_ADDRESS local = {0}, own = {0};
    socklen_t length;
    long udp4 = socket(AF_INET, SOCK_DGRAM, 0);
    long udp6 = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);
    unsigned attempts;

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
    for (attempts = 0; attempts < 40; attempts++) {
        if (Fcntl(udp6, (long)&info, PTOS_IP_IF_GET) == 0 &&
            (info.flags & PTOS_IP_IF_IPV6_READY))
            break;
        Fpoll_time64(NULL, 0, 100);
    }
    CHECK((info.flags & (PTOS_IP_IF_UP | PTOS_IP_IF_CARRIER | PTOS_IP_IF_IPV6_READY)) ==
          (PTOS_IP_IF_UP | PTOS_IP_IF_CARRIER | PTOS_IP_IF_IPV6_READY));
    CHECK(connect(udp4, &peer4.sa, sizeof(peer4.v4)) == 0);
    length = sizeof(local);
    CHECK(getsockname(udp4, &local.sa, &length) == 0 && length == sizeof(local.v4) &&
          local.v4.family == AF_INET && local.v4.port[0] >= 192 &&
          !memcmp(local.v4.address, config.ipv4, sizeof(config.ipv4)));
    CHECK(connect(udp6, &peer6.sa, sizeof(peer6.v6)) == 0);
    length = sizeof(local);
    CHECK(getsockname(udp6, &local.sa, &length) == 0 && length == sizeof(local.v6) &&
          local.v6.family == PTOS_AF_INET6 && local.v6.port[0] >= 192 &&
          !memcmp(local.v6.address, config.ipv6, sizeof(config.ipv6)));
    own.v4.family = AF_INET;
    memcpy(own.v4.address, config.ipv4, sizeof(config.ipv4));
    own_address_datagram(udp4, own, sizeof(own.v4));
    own = (IP_ADDRESS){.v6 = {.family = PTOS_AF_INET6}};
    memcpy(own.v6.address, config.ipv6, sizeof(config.ipv6));
    own_address_datagram(udp6, own, sizeof(own.v6));
    config = (PTOS_IP_IF_CONFIG){.version = PTOS_IP_IF_VERSION, .size = sizeof(config), .id = info.id};
    CHECK(Fcntl(udp4, (long)&config, PTOS_IP_IF_SET) == 0);
done:
    if (udp4 >= 0)
        close(udp4);
    if (udp6 >= 0)
        close(udp6);
    ptest_pass();
}
