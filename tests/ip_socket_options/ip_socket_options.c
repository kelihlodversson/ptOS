/* Exercise configured IP socket behavior through the XFS ABI. */
#include "test.h"
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/osbind.h>
#include <mint/poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../include/ip_interface_abi.h"
#include "../../include/socket_abi.h"
#include "../../include/unix_socket_abi.h"

#define CHECK(expr) ptest_assert_msg((expr), #expr)
#define FIONREAD_COMMAND 0x4601
#define FIONWRITE_COMMAND 0x4602
#define GEMDOS_INVALID_ARG (-25L)
#define GEMDOS_BAD_ADDRESS (-40L)
#define GEMDOS_ACCESS_DENIED (-36L)
#define GEMDOS_NO_SUCH_FILE (-33L)

static const PTOS_SOCKADDR_IN loopback = {.family = PTOS_AF_INET, .address = {127, 0, 0, 1}};
static const PTOS_SOCKADDR_IN6 loopback6 = {.family = PTOS_AF_INET6, .address = {[15] = 1}};

void test_ip_socket_options(void);

static void close_fd(long fd)
{
    if (fd >= 0)
        CHECK(close(fd) == 0);
}

static int set_option(long fd, int level, int name, long value)
{
    return setsockopt(fd, level, name, &value, sizeof(value));
}

static void check_option(long fd, int level, int name, long expected)
{
    long value = -1;
    socklen_t length = sizeof(value);

    CHECK(getsockopt(fd, level, name, &value, &length) == 0 && length == sizeof(value) && value == expected);
}

static BOOL readable(long fd, long timeout)
{
    POLLFD poll = {.fd = fd, .events = POLLIN};

    return Fpoll_time64(&poll, 1, timeout) == 1 && (poll.revents & POLLIN);
}

static void check_buffer_ioctl(long fd, short command, long expected)
{
    long bytes = -1;

    CHECK(Fcntl(fd, (long)&bytes, command) == 0 && bytes == expected);
}

static void check_bind_privilege(int family, int type)
{
    union {
        PTOS_SOCKADDR_IN v4;
        PTOS_SOCKADDR_IN6 v6;
        struct sockaddr address;
    } local = {.v4 = loopback};
    socklen_t length = sizeof(local.v4), reported_length;
    UBYTE *port = local.v4.port;
    long fd = socket(family, type, 0), ephemeral = socket(family, type, 0);

    if (family == PTOS_AF_INET6) {
        local.v6 = loopback6;
        length = sizeof(local.v6);
        port = local.v6.port;
    }
    CHECK(fd >= 0 && fd <= INT16_MAX && ephemeral >= 0);
    if (fd < 0 || fd > INT16_MAX || ephemeral < 0) {
        close_fd(ephemeral);
        close_fd(fd);
        return;
    }
    CHECK(Pseteuid(123) == 123 && Pgetuid() == 0 && Pgeteuid() == 123);
    port[1] = 1;
    CHECK(bind(fd, &local.address, length) == -1 && errno == EACCES);
    port[0] = 3;
    port[1] = 255;
    CHECK(trap_1_wwll(GEMDOS_FBIND, (short)fd, (long)(uintptr_t)&local, (long)length) == GEMDOS_ACCESS_DENIED);
    port[0] = 4;
    port[1] = 0;
    CHECK(bind(fd, &local.address, length) == 0);
    port[0] = 0;
    CHECK(bind(ephemeral, &local.address, length) == 0);
    reported_length = length;
    CHECK(getsockname(ephemeral, &local.address, &reported_length) == 0 && reported_length == length && port[0] >= 4);
    CHECK(Pseteuid(0) == 0 && Pgeteuid() == 0);
    close_fd(ephemeral);
    close_fd(fd);

    fd = socket(family, type, 0);
    CHECK(fd >= 0);
    if (fd >= 0) {
        port[0] = 3;
        port[1] = 255;
        CHECK(bind(fd, &local.address, length) == 0);
        close_fd(fd);
    }
}

static void check_reuse(int type)
{
    PTOS_SOCKADDR_IN6 any = {.family = PTOS_AF_INET6}, exact = loopback6;
    long wildcard = socket(PTOS_AF_INET6, type, 0);
    long specific = socket(PTOS_AF_INET6, type, 0);
    socklen_t length = sizeof(any);

    CHECK(wildcard >= 0 && specific >= 0);
    if (wildcard < 0 || specific < 0)
        goto done;
    check_option(wildcard, SOL_SOCKET, PTOS_SO_REUSEADDR, 0);
    CHECK(set_option(wildcard, SOL_SOCKET, PTOS_SO_REUSEADDR, 1) == 0);
    CHECK(bind(wildcard, (const struct sockaddr *)&any, sizeof(any)) == 0);
    CHECK(getsockname(wildcard, (struct sockaddr *)&any, &length) == 0 && length == sizeof(any));
    memcpy(exact.port, any.port, sizeof(exact.port));
    CHECK(bind(specific, (const struct sockaddr *)&exact, sizeof(exact)) == -1 && errno == EADDRINUSE);
    CHECK(set_option(specific, SOL_SOCKET, PTOS_SO_REUSEADDR, 1) == 0);
    CHECK(bind(specific, (const struct sockaddr *)&exact, sizeof(exact)) == 0);
    CHECK(set_option(specific, SOL_SOCKET, PTOS_SO_REUSEADDR, 0) == -1 && errno == EINVAL);
    check_option(specific, SOL_SOCKET, PTOS_SO_REUSEADDR, 1);
    if (type == SOCK_STREAM) {
        CHECK(listen(wildcard, 1) == 0);
        CHECK(listen(specific, 1) == -1 && errno == EADDRINUSE);
    } else {
        long sender = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);

        CHECK(sender >= 0);
        if (sender >= 0) {
            CHECK(sendto(sender, "U", 1, 0, (const struct sockaddr *)&exact, sizeof(exact)) == 1);
            CHECK(readable(specific, 1000));
            CHECK(!readable(wildcard, 0));
            close_fd(sender);
        }
    }

done:
    close_fd(specific);
    close_fd(wildcard);
}

static void udp_buffers(void)
{
    PTOS_SOCKADDR_IN name = loopback;
    long receiver = socket(PTOS_AF_INET, SOCK_DGRAM, 0);
    long sender = socket(PTOS_AF_INET, SOCK_DGRAM, 0);
    socklen_t length = sizeof(name);
    char data[3] = {0};
    struct iovec vecs[] = {{"12", 2}, {"34", 2}};
    struct msghdr message = {.msg_iov = vecs, .msg_iovlen = 2};

    CHECK(receiver >= 0 && sender >= 0);
    if (receiver < 0 || sender < 0)
        goto done;
    check_option(sender, SOL_SOCKET, SO_SNDBUF, 1200);
    check_option(receiver, SOL_SOCKET, SO_RCVBUF, 4800);
    CHECK(set_option(sender, SOL_SOCKET, PTOS_SO_KEEPALIVE, 1) == -1 && errno == ENOPROTOOPT);
    CHECK(set_option(sender, PTOS_IPPROTO_TCP, PTOS_TCP_NODELAY, 1) == -1 && errno == ENOPROTOOPT);
    CHECK(set_option(sender, SOL_SOCKET, SO_SNDBUF, 0) == -1 && errno == EINVAL);
    CHECK(set_option(sender, SOL_SOCKET, SO_SNDBUF, 3) == 0);
    CHECK(set_option(receiver, SOL_SOCKET, SO_RCVBUF, 3) == 0);
    check_option(sender, SOL_SOCKET, SO_SNDBUF, 3);
    check_option(receiver, SOL_SOCKET, SO_RCVBUF, 3);
    check_buffer_ioctl(sender, FIONWRITE_COMMAND, 3);
    CHECK(bind(receiver, (const struct sockaddr *)&name, sizeof(name)) == 0);
    CHECK(getsockname(receiver, (struct sockaddr *)&name, &length) == 0 && length == sizeof(name));
    CHECK(connect(sender, (const struct sockaddr *)&name, sizeof(name)) == 0);
    CHECK(sendmsg(sender, &message, 0) == -1 && errno == EMSGSIZE);
    CHECK(!readable(receiver, 0));
    CHECK(send(sender, "ab", 2, 0) == 2);
    CHECK(send(sender, "cd", 2, 0) == 2);
    CHECK(readable(receiver, 1000));
    CHECK(set_option(receiver, SOL_SOCKET, SO_RCVBUF, 1) == 0);
    CHECK(recv(receiver, data, sizeof(data), MSG_DONTWAIT) == 2 && !memcmp(data, "ab", 2));
    CHECK(!readable(receiver, 0));
    CHECK(send(sender, "E", 1, 0) == 1 && readable(receiver, 1000));
    CHECK(recv(receiver, data, sizeof(data), MSG_DONTWAIT) == 1 && data[0] == 'E');

done:
    close_fd(sender);
    close_fd(receiver);
}

static void tcp_options(void)
{
    PTOS_SOCKADDR_IN local = loopback;
    socklen_t length = sizeof(local);
    long listener = socket(PTOS_AF_INET, SOCK_STREAM, 0);
    long client = socket(PTOS_AF_INET, SOCK_STREAM, 0), accepted = -1;
    char data[512], received[512];
    BOOL ready;

    CHECK(listener >= 0 && client >= 0);
    if (listener < 0 || client < 0)
        goto done;
    check_option(listener, SOL_SOCKET, PTOS_SO_KEEPALIVE, 0);
    check_option(listener, PTOS_IPPROTO_TCP, PTOS_TCP_NODELAY, 0);
    check_option(listener, SOL_SOCKET, SO_SNDBUF, 1024);
    check_option(listener, SOL_SOCKET, SO_RCVBUF, 2048);
    CHECK(set_option(listener, SOL_SOCKET, 6, 1) == -1 && errno == ENOPROTOOPT); /* SO_BROADCAST */
    CHECK(set_option(listener, SOL_SOCKET, 11, 1) == -1 && errno == ENOPROTOOPT); /* SO_LINGER */
    CHECK(set_option(listener, SOL_SOCKET, SO_RCVBUF, -1) == -1 && errno == EINVAL);
    CHECK(set_option(listener, SOL_SOCKET, PTOS_SO_KEEPALIVE, 1) == 0);
    CHECK(set_option(listener, PTOS_IPPROTO_TCP, PTOS_TCP_NODELAY, 1) == 0);
    CHECK(set_option(listener, SOL_SOCKET, SO_SNDBUF, 128) == 0);
    CHECK(set_option(listener, SOL_SOCKET, SO_RCVBUF, 1) == 0);
    CHECK(set_option(client, PTOS_IPPROTO_TCP, PTOS_TCP_NODELAY, 1) == 0);
    CHECK(bind(listener, (const struct sockaddr *)&local, sizeof(local)) == 0);
    CHECK(getsockname(listener, (struct sockaddr *)&local, &length) == 0 && length == sizeof(local));
    CHECK(listen(listener, 1) == 0);
    CHECK(connect(client, (const struct sockaddr *)&local, sizeof(local)) == 0);
    ready = readable(listener, 1000);
    CHECK(ready);
    if (!ready)
        goto done;
    accepted = accept(listener, NULL, NULL);
    CHECK(accepted >= 0);
    if (accepted < 0)
        goto done;
    check_option(accepted, SOL_SOCKET, PTOS_SO_KEEPALIVE, 1);
    check_option(accepted, PTOS_IPPROTO_TCP, PTOS_TCP_NODELAY, 1);
    check_option(accepted, SOL_SOCKET, SO_SNDBUF, 128);
    check_option(accepted, SOL_SOCKET, SO_RCVBUF, 512);
    check_buffer_ioctl(accepted, FIONWRITE_COMMAND, 128);
    CHECK(set_option(accepted, SOL_SOCKET, PTOS_SO_KEEPALIVE, 0) == 0);
    check_option(accepted, SOL_SOCKET, PTOS_SO_KEEPALIVE, 0);
    check_option(listener, SOL_SOCKET, PTOS_SO_KEEPALIVE, 1);
    CHECK(set_option(accepted, PTOS_IPPROTO_TCP, PTOS_TCP_NODELAY, 0) == 0);
    check_option(accepted, PTOS_IPPROTO_TCP, PTOS_TCP_NODELAY, 0);

    memset(data, 'R', sizeof(data));
    CHECK(send(accepted, data, sizeof(data), MSG_DONTWAIT) == 128 && readable(client, 1000));
    CHECK(recv(client, received, sizeof(received), MSG_DONTWAIT) == 128 && !memcmp(data, received, 128));
    memset(data, 'A', sizeof(data));
    CHECK(send(client, data, sizeof(data), MSG_DONTWAIT) == sizeof(data));
    memset(data, 'B', sizeof(data));
    CHECK(send(client, data, sizeof(data), MSG_DONTWAIT) == sizeof(data));
    CHECK(readable(accepted, 1000));
    check_buffer_ioctl(accepted, FIONREAD_COMMAND, sizeof(data));
    CHECK(recv(accepted, received, sizeof(received), MSG_DONTWAIT) == sizeof(received));
    CHECK(received[0] == 'A' && received[sizeof(received) - 1] == 'A');
    CHECK(readable(accepted, 2000));
    CHECK(recv(accepted, received, sizeof(received), MSG_DONTWAIT) == sizeof(received) &&
          !memcmp(data, received, sizeof(data)));

done:
    close_fd(accepted);
    close_fd(client);
    close_fd(listener);
}

static void check_interface_configuration(void)
{
    long udp = socket(PTOS_AF_INET, SOCK_DGRAM, 0);
    long tcp = socket(PTOS_AF_INET6, SOCK_STREAM, 0);
    PTOS_IP_IF_CONFIG info = {.version = PTOS_IP_IF_VERSION, .size = sizeof(info)};
    PTOS_IP_IF_CONFIG config = {
        .version = PTOS_IP_IF_VERSION, .size = sizeof(config), .flags = PTOS_IP_IF_UP,
        .ipv4 = {198, 51, 100, 1}, .mask = {255, 255, 255, 0},
        .ipv6 = {0x20, 1, 0x0d, 0xb8, [15] = 2},
    };

    CHECK(udp >= 0 && tcp >= 0);
    if (udp < 0 || tcp < 0)
        goto done;
    CHECK(Fcntl(tcp, 0x100, PTOS_IP_IF_NEXT) == GEMDOS_BAD_ADDRESS);
    CHECK(Fcntl(udp, 0x100, PTOS_IP_IF_SET) == GEMDOS_BAD_ADDRESS);
    CHECK(Fcntl(tcp, (long)&info, PTOS_IP_IF_NEXT) == 0);
    CHECK(info.id && !strcmp(info.name, "cfg") && info.mtu == 1500 && !info.flags);
    config.id = info.id;
    config.size--;
    CHECK(Fcntl(tcp, (long)&config, PTOS_IP_IF_SET) == GEMDOS_INVALID_ARG);
    config.size++;
    CHECK(Fcntl(tcp, (long)&config, PTOS_IP_IF_SET) == 0);
    CHECK(Fcntl(udp, (long)&info, PTOS_IP_IF_GET) == 0 && info.flags == PTOS_IP_IF_UP);
    CHECK(!memcmp(info.ipv4, config.ipv4, sizeof(info.ipv4)));
    CHECK(!memcmp(info.ipv6, config.ipv6, sizeof(info.ipv6)));

    CHECK(Pseteuid(123) == 123 && Pgetuid() == 0 && Pgeteuid() == 123);
    config.ipv4[3] = 2;
    CHECK(Fcntl(udp, (long)&config, PTOS_IP_IF_SET) == GEMDOS_ACCESS_DENIED);
    CHECK(Fcntl(tcp, (long)&info, PTOS_IP_IF_GET) == 0 && info.ipv4[3] == 1);
    CHECK(Pseteuid(0) == 0 && Pgeteuid() == 0);
    config = (PTOS_IP_IF_CONFIG){.version = PTOS_IP_IF_VERSION, .size = sizeof(config), .id = info.id};
    CHECK(Fcntl(udp, (long)&config, PTOS_IP_IF_SET) == 0);
    CHECK(Fcntl(udp, (long)&info, PTOS_IP_IF_GET) == 0 && !info.flags && !info.ipv4[0] && !info.ipv6[0]);

done:
    close_fd(tcp);
    close_fd(udp);
}

static long legacy_if_ioctl(long fd, UWORD command, PTOS_MINT_IFREQ *interface)
{
    return (long)trap_1_wwlw(0x104, (short)fd, (long)(uintptr_t)interface, (short)command);
}

static void check_legacy_interface_configuration(void)
{
    static const UBYTE address[4] = {198, 51, 100, 1};
    static const UBYTE subnet[4] = {255, 255, 255, 128};
    static const UBYTE broadcast[4] = {198, 51, 100, 127};
    static const UBYTE mac[6] = {2, 0, 0, 0, 0, 1};
    long udp = socket(PTOS_AF_INET, SOCK_DGRAM, 0);
    long tcp = socket(PTOS_AF_INET, SOCK_STREAM, 0);
    PTOS_MINT_IFREQ request = {.name = "CFg000"};
    PTOS_IP_IF_CONFIG native = {.version = PTOS_IP_IF_VERSION, .size = sizeof(native)};
    PTOS_IP_IF_STATS_REQUEST stats = {.version = PTOS_IP_IF_VERSION, .size = sizeof(stats)};
    ULONG id;

    CHECK(udp >= 0 && udp <= INT16_MAX && tcp >= 0);
    if (udp < 0 || udp > INT16_MAX || tcp < 0)
        goto done;
    CHECK(Fcntl(tcp, (long)&native, PTOS_IP_IF_NEXT) == 0 && !strcmp(native.name, "cfg"));
    id = native.id;
    stats.id = id;
    stats.size--;
    CHECK(Fcntl(tcp, (long)&stats, PTOS_IP_IF_STATS) == GEMDOS_INVALID_ARG);
    stats.size++;
    CHECK(Fcntl(tcp, (long)&stats, PTOS_IP_IF_STATS) == 0 && stats.id == id);
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFSTATS, &request) == 0 &&
          !memcmp(&request.value.statistics, &stats.counters, sizeof(stats.counters)));
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFMTU, (PTOS_MINT_IFREQ *)0x100) == GEMDOS_BAD_ADDRESS);
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCSIFFLAGS, (PTOS_MINT_IFREQ *)0x100) == GEMDOS_BAD_ADDRESS);
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFMTU, &request) == 0 && request.value.mtu == 1500);
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFHWADDR, &request) == 0);
    CHECK(request.value.link.family == PTOS_MINT_AF_LINK && request.value.link.type == 1 &&
          request.value.link.length == sizeof(mac) && !memcmp(request.value.link.address, mac, sizeof(mac)));
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFFLAGS, &request) == 0 &&
          request.value.flags == PTOS_MINT_IFF_BROADCAST);
    request.value.ipv4.family = PTOS_AF_INET;
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFADDR, &request) == GEMDOS_INVALID_ARG);

    native = (PTOS_IP_IF_CONFIG){
        .version = PTOS_IP_IF_VERSION, .size = sizeof(native), .id = id,
        .ipv6 = {0x20, 1, 0x0d, 0xb8, [15] = 3},
    };
    CHECK(Fcntl(tcp, (long)&native, PTOS_IP_IF_SET) == 0);
    request.value.ipv4 = (PTOS_SOCKADDR_IN){.family = PTOS_AF_INET};
    memcpy(request.value.ipv4.address, address, sizeof(address));
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCSIFADDR, &request) == 0);
    CHECK(Fcntl(tcp, (long)&native, PTOS_IP_IF_GET) == 0 && !memcmp(native.ipv4, address, sizeof(address)));
    CHECK(native.mask[0] == 255 && native.mask[1] == 255 && native.mask[2] == 255 && !native.mask[3]);

    memcpy(request.value.ipv4.address, subnet, sizeof(subnet));
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCSIFNETMASK, &request) == 0);
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFNETMASK, &request) == 0 &&
          !memcmp(request.value.ipv4.address, subnet, sizeof(subnet)));
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFBRDADDR, &request) == 0 &&
          !memcmp(request.value.ipv4.address, broadcast, sizeof(broadcast)));
    request.value.flags = PTOS_MINT_IFF_UP | PTOS_MINT_IFF_BROADCAST;
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCSIFFLAGS, &request) == 0);
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFFLAGS, &request) == 0 &&
          request.value.flags == (PTOS_MINT_IFF_UP | PTOS_MINT_IFF_BROADCAST));
    CHECK(Fcntl(tcp, (long)&native, PTOS_IP_IF_GET) == 0 && native.flags == PTOS_IP_IF_UP && native.ipv6[15] == 3);

    CHECK(Pseteuid(123) == 123 && Pgetuid() == 0);
    request.value.ipv4 = (PTOS_SOCKADDR_IN){.family = PTOS_AF_INET, .address = {198, 51, 100, 2}};
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCSIFADDR, &request) == GEMDOS_ACCESS_DENIED);
    CHECK(Fcntl(tcp, (long)&stats, PTOS_IP_IF_STATS) == 0);
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFADDR, &request) == 0 &&
          !memcmp(request.value.ipv4.address, address, sizeof(address)));
    CHECK(Pseteuid(0) == 0 && Pgeteuid() == 0);

    strcpy(request.name, "cfg1");
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFMTU, &request) == GEMDOS_NO_SUCH_FILE);
    strcpy(request.name, "cfg32768");
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFMTU, &request) == GEMDOS_INVALID_ARG);
    memset(request.name, 'c', sizeof(request.name));
    CHECK(legacy_if_ioctl(udp, GEMDOS_SIOCGIFMTU, &request) == GEMDOS_INVALID_ARG);
    native = (PTOS_IP_IF_CONFIG){.version = PTOS_IP_IF_VERSION, .size = sizeof(native), .id = id};
    CHECK(Fcntl(tcp, (long)&native, PTOS_IP_IF_SET) == 0);

done:
    close_fd(tcp);
    close_fd(udp);
}

void test_ip_socket_options(void)
{
    ptest_begin("IP privileged bind policy");
    check_bind_privilege(PTOS_AF_INET, SOCK_DGRAM);
    check_bind_privilege(PTOS_AF_INET, SOCK_STREAM);
    check_bind_privilege(PTOS_AF_INET6, SOCK_DGRAM);
    check_bind_privilege(PTOS_AF_INET6, SOCK_STREAM);
    ptest_pass();
    ptest_begin("UDP socket options");
    check_reuse(SOCK_DGRAM);
    udp_buffers();
    ptest_pass();
    ptest_begin("TCP socket options");
    check_reuse(SOCK_STREAM);
    tcp_options();
    ptest_pass();
    ptest_begin("IP interface configuration controls");
    check_interface_configuration();
    ptest_pass();
    ptest_begin("FreeMiNT IPv4 interface controls");
    check_legacy_interface_configuration();
    ptest_pass();
}
