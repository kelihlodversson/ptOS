/* Exercise mapped names and IPv6 wildcard binding through native sockets. */
#include "test.h"
#include <errno.h>
#include <mint/poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../include/socket_abi.h"

typedef union {
    struct sockaddr sa;
    PTOS_SOCKADDR_IN v4;
    PTOS_SOCKADDR_IN6 v6;
} IP_ADDRESS;

static const IP_ADDRESS ipv4 = {.v4 = {.family = PTOS_AF_INET, .address = {127, 0, 0, 1}}};
static const IP_ADDRESS ipv6 = {.v6 = {.family = PTOS_AF_INET6, .address = {[15] = 1}}};
static const IP_ADDRESS any6 = {.v6 = {.family = PTOS_AF_INET6}};
static const IP_ADDRESS mapped4 = {
    .v6 = {.family = PTOS_AF_INET6, .address = {[10] = 255, [11] = 255, [12] = 127, [15] = 1}}
};

void test_ip_dual_stack(void);

#define CHECK(expr) ptest_assert_msg((expr), #expr)
#define LEVEL PTOS_IPPROTO_IPV6
#define OPTION PTOS_IPV6_V6ONLY

static void close_fd(long fd)
{
    if (fd >= 0)
        CHECK(close(fd) == 0);
}

static BOOL readable(long fd, long timeout)
{
    POLLFD poll = {.fd = fd, .events = POLLIN};

    return Fpoll_time64(&poll, 1, timeout) == 1 && (poll.revents & POLLIN);
}

static BOOL local_name(long fd, IP_ADDRESS *out, socklen_t address_size)
{
    socklen_t length = sizeof(*out);

    return getsockname(fd, &out->sa, &length) == 0 && length == address_size &&
        (out->v4.port[0] || out->v4.port[1]);
}

static void same_port(IP_ADDRESS *address, const IP_ADDRESS *source)
{
    memcpy(address->v4.port, source->v4.port, sizeof(address->v4.port));
}

static void check_v6only(long fd, long expected)
{
    long setting = -1;
    socklen_t length = sizeof(setting);

    CHECK(getsockopt(fd, LEVEL, OPTION, &setting, &length) == 0 &&
          length == sizeof(setting) && setting == expected);
}

static void check_native_ipv6_overlap(int type)
{
    IP_ADDRESS local = ipv6, wildcard = any6;
    long native = socket(PTOS_AF_INET6, type, 0);
    long dual = socket(PTOS_AF_INET6, type, 0);

    CHECK(native >= 0 && dual >= 0);
    if (native < 0 || dual < 0)
        goto done;
    CHECK(bind(native, &local.sa, sizeof(local.v6)) == 0 &&
          local_name(native, &local, sizeof(local.v6)));
    same_port(&wildcard, &local);
    CHECK(bind(dual, &wildcard.sa, sizeof(wildcard.v6)) == -1 && errno == EADDRINUSE);
    CHECK(close(native) == 0);
    native = -1;
    CHECK(bind(dual, &wildcard.sa, sizeof(wildcard.v6)) == 0);
    native = socket(PTOS_AF_INET6, type, 0);
    CHECK(native >= 0);
    if (native >= 0)
        CHECK(bind(native, &local.sa, sizeof(local.v6)) == -1 && errno == EADDRINUSE);

done:
    close_fd(dual);
    close_fd(native);
}

static void check_binding_policy(int type)
{
    IP_ADDRESS local = ipv4, wildcard = any6, destination = mapped4;
    long fd4 = socket(PTOS_AF_INET, type, 0);
    long fd6 = socket(PTOS_AF_INET6, type, 0);
    long setting = 1, value, peer = -1;
    socklen_t length = sizeof(value);

    CHECK(fd4 >= 0 && fd6 >= 0);
    if (fd4 < 0 || fd6 < 0)
        goto done;
    check_v6only(fd6, 0);
    CHECK(getsockopt(fd4, LEVEL, OPTION, &value, &length) == -1 && errno == ENOPROTOOPT);
    CHECK(setsockopt(fd4, LEVEL, OPTION, &setting, sizeof(setting)) == -1 && errno == ENOPROTOOPT);
    CHECK(setsockopt(fd6, LEVEL, OPTION, &setting, sizeof(setting) - 1) == -1 && errno == EINVAL);
    CHECK(setsockopt(fd6, LEVEL, OPTION, &setting, sizeof(setting)) == 0);
    check_v6only(fd6, 1);
    setting = 0;
    CHECK(setsockopt(fd6, LEVEL, OPTION, &setting, sizeof(setting)) == 0);
    check_v6only(fd6, 0);
    CHECK(bind(fd4, &local.sa, sizeof(local.v4)) == 0);
    CHECK(local_name(fd4, &local, sizeof(local.v4)));
    same_port(&wildcard, &local);
    same_port(&destination, &local);
    CHECK(bind(fd6, &wildcard.sa, sizeof(wildcard.v6)) == -1 && errno == EADDRINUSE);
    setting = 1;
    CHECK(setsockopt(fd6, LEVEL, OPTION, &setting, sizeof(setting)) == 0);
    check_v6only(fd6, 1);
    CHECK(bind(fd6, &mapped4.sa, sizeof(mapped4.v6)) == -1 && errno == EAFNOSUPPORT);
    CHECK(connect(fd6, &destination.sa, sizeof(destination.v6)) == -1 && errno == EAFNOSUPPORT);
    if (type == SOCK_DGRAM)
        CHECK(sendto(fd6, "!", 1, MSG_DONTWAIT, &destination.sa, sizeof(destination.v6)) == -1 &&
              errno == EAFNOSUPPORT);
    CHECK(bind(fd6, &wildcard.sa, sizeof(wildcard.v6)) == 0);
    setting = 0;
    CHECK(setsockopt(fd6, LEVEL, OPTION, &setting, sizeof(setting)) == -1 && errno == EINVAL);
    check_v6only(fd6, 1);
    peer = socket(PTOS_AF_INET, type, 0);
    CHECK(peer >= 0);
    if (peer >= 0) {
        if (type == SOCK_STREAM) {
            CHECK(listen(fd4, 1) == 0 && listen(fd6, 1) == 0);
            CHECK(connect(peer, &local.sa, sizeof(local.v4)) == 0);
        } else {
            CHECK(sendto(peer, "4", 1, 0, &local.sa, sizeof(local.v4)) == 1);
        }
        CHECK(readable(fd4, 1000));
        CHECK(!readable(fd6, 0));
        close_fd(peer);
        close_fd(fd4);
        fd4 = -1;
        peer = socket(PTOS_AF_INET, type, 0);
        CHECK(peer >= 0);
        if (peer >= 0) {
            if (type == SOCK_STREAM)
                CHECK(connect(peer, &local.sa, sizeof(local.v4)) == -1 && errno == ECONNREFUSED);
            else
                CHECK(sendto(peer, "4", 1, 0, &local.sa, sizeof(local.v4)) == 1);
            CHECK(!readable(fd6, 50));
        }
    }

done:
    close_fd(peer);
    close_fd(fd6);
    close_fd(fd4);
}

static void dual_udp(void)
{
    IP_ADDRESS local = any6, target4 = ipv4, target6 = ipv6, peer4, peer6, actual;
    long fd6 = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);
    long sender4 = socket(PTOS_AF_INET, SOCK_DGRAM, 0);
    long sender6 = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);
    char byte;
    struct iovec vec = {&byte, 1};
    struct msghdr in = {.msg_name = &actual, .msg_iov = &vec, .msg_iovlen = 1};
    socklen_t length;

    CHECK(fd6 >= 0 && sender4 >= 0 && sender6 >= 0);
    if (fd6 < 0 || sender4 < 0 || sender6 < 0)
        goto done;
    CHECK(bind(fd6, &local.sa, sizeof(local.v6)) == 0 && local_name(fd6, &local, sizeof(local.v6)));
    same_port(&target4, &local);
    same_port(&target6, &local);
    CHECK(bind(sender4, &target4.sa, sizeof(target4.v4)) == -1 && errno == EADDRINUSE);
    CHECK(sendto(sender4, "4", 1, 0, &target4.sa, sizeof(target4.v4)) == 1);
    CHECK(local_name(sender4, &actual, sizeof(actual.v4)));
    peer4 = mapped4;
    same_port(&peer4, &actual);
    CHECK(sendto(sender6, "6", 1, 0, &target6.sa, sizeof(target6.v6)) == 1);
    CHECK(local_name(sender6, &actual, sizeof(actual.v6)));
    peer6 = ipv6;
    same_port(&peer6, &actual);
    CHECK(readable(fd6, 1000));
    in.msg_namelen = sizeof(actual);
    CHECK(recvmsg(fd6, &in, MSG_DONTWAIT) == 1 && byte == '4' &&
          in.msg_namelen == sizeof(actual.v6) && !memcmp(&actual, &peer4, sizeof(actual.v6)));
    in.msg_namelen = sizeof(actual);
    CHECK(recvmsg(fd6, &in, MSG_DONTWAIT) == 1 && byte == '6' &&
          in.msg_namelen == sizeof(actual.v6) && !memcmp(&actual, &peer6, sizeof(actual.v6)));

    CHECK(connect(fd6, &peer4.sa, sizeof(peer4.v6)) == 0);
    target6 = mapped4;
    same_port(&target6, &local);
    CHECK(local_name(fd6, &actual, sizeof(actual.v6)) && !memcmp(&actual, &target6, sizeof(actual.v6)));
    length = sizeof(actual);
    CHECK(getpeername(fd6, &actual.sa, &length) == 0 && length == sizeof(actual.v6) &&
          !memcmp(&actual, &peer4, sizeof(actual.v6)));
    CHECK(send(fd6, "R", 1, 0) == 1 && readable(sender4, 1000));
    length = sizeof(actual);
    CHECK(recvfrom(sender4, &byte, 1, MSG_DONTWAIT, &actual.sa, &length) == 1 && byte == 'R' &&
          length == sizeof(actual.v4) && !memcmp(&actual, &target4, sizeof(actual.v4)));
    peer4.v6.address[15] = 2;
    CHECK(sendto(fd6, "!", 1, MSG_DONTWAIT, &peer4.sa, sizeof(peer4.v6)) == -1 && errno == EACCES);

done:
    close_fd(sender6);
    close_fd(sender4);
    close_fd(fd6);
}

static void mapped_tcp(BOOL mapped_client)
{
    IP_ADDRESS listener_name = mapped_client ? ipv4 : any6;
    IP_ADDRESS client_name = mapped_client ? mapped4 : ipv4;
    IP_ADDRESS expected_source = mapped_client ? ipv4 : mapped4;
    IP_ADDRESS expected_target = mapped_client ? ipv4 : mapped4;
    IP_ADDRESS target = mapped_client ? mapped4 : ipv4, actual;
    socklen_t listener_size = mapped_client ? sizeof(listener_name.v4) : sizeof(listener_name.v6);
    socklen_t client_size = mapped_client ? sizeof(client_name.v6) : sizeof(client_name.v4);
    long listener = socket(mapped_client ? PTOS_AF_INET : PTOS_AF_INET6, SOCK_STREAM, 0);
    long client = socket(mapped_client ? PTOS_AF_INET6 : PTOS_AF_INET, SOCK_STREAM, 0);
    long accepted = -1;
    socklen_t length;
    BOOL ready;
    char byte;

    CHECK(listener >= 0 && client >= 0);
    if (listener < 0 || client < 0)
        goto done;
    CHECK(bind(listener, &listener_name.sa, listener_size) == 0 &&
          local_name(listener, &listener_name, listener_size) && listen(listener, 1) == 0);
    same_port(&target, &listener_name);
    if (mapped_client)
        CHECK(bind(client, &client_name.sa, client_size) == 0);
    else
        CHECK(bind(client, &target.sa, client_size) == -1 && errno == EADDRINUSE);
    CHECK(connect(client, &target.sa, client_size) == 0);
    CHECK(local_name(client, &actual, client_size));
    same_port(&client_name, &actual);
    same_port(&expected_source, &actual);
    CHECK(!memcmp(&actual, &client_name, client_size));
    length = sizeof(actual);
    CHECK(getpeername(client, &actual.sa, &length) == 0 && length == client_size &&
          !memcmp(&actual, &target, client_size));
    ready = readable(listener, 1000);
    CHECK(ready);
    if (!ready)
        goto done;
    length = sizeof(actual);
    accepted = accept(listener, &actual.sa, &length);
    CHECK(accepted >= 0 && length == listener_size && !memcmp(&actual, &expected_source, listener_size));
    if (accepted < 0)
        goto done;
    same_port(&expected_target, &listener_name);
    CHECK(local_name(accepted, &actual, listener_size) && !memcmp(&actual, &expected_target, listener_size));
    if (!mapped_client)
        check_v6only(accepted, 0);
    CHECK(send(accepted, "T", 1, 0) == 1 && readable(client, 1000));
    CHECK(recv(client, &byte, 1, MSG_DONTWAIT) == 1 && byte == 'T');

done:
    close_fd(accepted);
    close_fd(client);
    close_fd(listener);
}

void test_ip_dual_stack(void)
{
    ptest_begin("IPv4-mapped UDP and IPv6-only binding");
    check_native_ipv6_overlap(SOCK_DGRAM);
    check_binding_policy(SOCK_DGRAM);
    dual_udp();
    ptest_pass();
    ptest_begin("IPv4-mapped TCP and IPv6-only binding");
    check_native_ipv6_overlap(SOCK_STREAM);
    check_binding_policy(SOCK_STREAM);
    mapped_tcp(FALSE);
    mapped_tcp(TRUE);
    ptest_pass();
}
