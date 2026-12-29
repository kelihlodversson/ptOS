/* Exercise TCP loopback through both GEMDOS descriptor widths. */
#include "test.h"
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/osbind.h>
#include <mint/poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../include/socket_abi.h"

typedef union {
    struct sockaddr sa;
    PTOS_SOCKADDR_IN v4;
    PTOS_SOCKADDR_IN6 v6;
} LOOPBACK_ADDRESS;

void test_tcp_loopback(void);

#define CHECK(expr) ptest_assert_msg((expr), #expr)
#define NONBLOCK 0x100

static BOOL wait_event(long fd, UWORD event)
{
    POLLFD poll = {.fd = fd, .events = event};

    return Fpoll_time64(&poll, 1, 2000) == 1 && (poll.revents & event);
}

static void check_stream_window(long client, long accepted)
{
    char send_buffer[600], receive_buffer[600];
    unsigned chunk, total = 0;
    long sent, received;

    for (chunk = 0; chunk < 6; chunk++) {
        memset(send_buffer, 'A' + chunk, sizeof(send_buffer));
        CHECK(wait_event(client, POLLOUT));
        sent = send(client, send_buffer, sizeof(send_buffer), MSG_DONTWAIT);
        CHECK(sent > 0 && sent <= 512);
        if (sent <= 0 || sent > 512)
            return;
        if (!chunk)
            CHECK(sent == 512);
        received = 0;
        while (received < sent) {
            long bytes;
            BOOL readable = wait_event(accepted, POLLIN);

            CHECK(readable);
            if (!readable)
                return;
            bytes = recv(accepted, receive_buffer + received, sent - received, MSG_DONTWAIT);
            CHECK(bytes > 0);
            if (bytes <= 0)
                return;
            received += bytes;
        }
        total += received;
        CHECK(!memcmp(send_buffer, receive_buffer, sent));
    }
    CHECK(total > 2048);
}

static void tcp_roundtrip(int family, LOOPBACK_ADDRESS loopback, socklen_t address_size, BOOL nonblock)
{
    const int32_t high_fd = 0x8000;
    LOOPBACK_ADDRESS bound, peer = {0}, name = {0}, target = loopback;
    socklen_t size;
    long listener, client, accepted = -1, rc, value = 0;
    char data[4] = {0};

    listener = trap_1_wlll(GEMDOS_FSOCKET, family, SOCK_STREAM, 0);
    client = socket(family, SOCK_STREAM, PTOS_IPPROTO_TCP);
    CHECK(listener >= 0 && client >= 0);
    if (listener < 0 || client < 0)
        goto close_sockets;
    memset(&bound, 0, sizeof(bound));
    bound.v4.family = family;
    CHECK(bind(listener, &bound.sa, address_size) == 0);
    CHECK(listen(listener, 2) == 0);
    CHECK(Fcntl(listener, NONBLOCK, F_SETFL) == 0);
    CHECK(accept(listener, NULL, NULL) == -1 && errno == EAGAIN);
    size = sizeof(bound);
    CHECK(getsockname(listener, &bound.sa, &size) == 0 && size == address_size);
    memcpy(target.v4.port, bound.v4.port, sizeof(target.v4.port));
    CHECK(target.v4.port[0] || target.v4.port[1]);
    size = sizeof(value);
    CHECK(getsockopt(listener, SOL_SOCKET, SO_ACCEPTCONN, &value, &size) == 0 && value == 1);
    if (nonblock)
        CHECK(Fcntl(client, NONBLOCK, F_SETFL) == 0);
    rc = connect(client, &target.sa, address_size);
    CHECK(rc == 0 || (nonblock && rc == -1 && errno == EINPROGRESS));
    CHECK(wait_event(client, POLLOUT));
    size = sizeof(value);
    CHECK(getsockopt(client, SOL_SOCKET, SO_ERROR, &value, &size) == 0 && value == 0);
    CHECK(wait_event(listener, POLLIN));
    size = sizeof(peer);
    accepted = accept(listener, &peer.sa, &size);
    CHECK(accepted >= 0 && size == address_size);
    if (accepted < 0)
        goto close_sockets;
    size = sizeof(name);
    CHECK(getsockname(client, &name.sa, &size) == 0 && size == address_size &&
          !memcmp(&name, &peer, address_size));
    memcpy(loopback.v4.port, name.v4.port, sizeof(loopback.v4.port));
    CHECK(!memcmp(&name, &loopback, address_size));
    size = sizeof(name);
    CHECK(getpeername(client, &name.sa, &size) == 0 && size == address_size &&
          !memcmp(&name, &target, address_size));
    size = sizeof(name);
    CHECK(getsockname(accepted, &name.sa, &size) == 0 && size == address_size &&
          !memcmp(&name, &target, address_size));
    rc = Fforce(high_fd, accepted);
    CHECK(rc == 0);
    if (rc != 0)
        goto close_sockets;
    CHECK(close(accepted) == 0);
    accepted = high_fd;
    CHECK(recv(accepted, data, sizeof(data), MSG_DONTWAIT) == -1 && errno == EAGAIN);
    CHECK(write(client, "ping", 4) == 4);
    CHECK(wait_event(accepted, POLLIN));
    CHECK(recv(accepted, data, 1, MSG_PEEK | MSG_DONTWAIT) == 1 && data[0] == 'p');
    CHECK(recv(accepted, data, 2, MSG_DONTWAIT) == 2 && !memcmp(data, "pi", 2));
    CHECK(recv(accepted, data, sizeof(data), MSG_DONTWAIT) == 2 && !memcmp(data, "ng", 2));
    check_stream_window(client, accepted);
    CHECK(shutdown(client, SHUT_WR) == 0);
    CHECK(send(client, "!", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE);
    CHECK(wait_event(accepted, POLLIN));
    CHECK(recv(accepted, data, sizeof(data), MSG_DONTWAIT) == 0);
    CHECK(send(accepted, "pong", 4, 0) == 4);
    CHECK(wait_event(client, POLLIN));
    CHECK(recv(client, data, sizeof(data), MSG_DONTWAIT) == 4 && !memcmp(data, "pong", 4));
    CHECK(shutdown(accepted, SHUT_WR) == 0);
    CHECK(wait_event(client, POLLIN));
    CHECK(recv(client, data, sizeof(data), MSG_DONTWAIT) == 0);

close_sockets:
    if (accepted >= 0)
        CHECK(close(accepted) == 0);
    if (client >= 0)
        CHECK(close(client) == 0);
    if (listener >= 0)
        CHECK(close(listener) == 0);
}

static void refused_connect(int family, LOOPBACK_ADDRESS target, socklen_t address_size)
{
    long bound = socket(family, SOCK_STREAM, 0);
    long client = socket(family, SOCK_STREAM, 0);
    long rc, value = 0;
    socklen_t size = sizeof(target);

    CHECK(bound >= 0 && client >= 0);
    if (bound < 0 || client < 0)
        goto close_sockets;
    CHECK(bind(bound, &target.sa, address_size) == 0);
    CHECK(getsockname(bound, &target.sa, &size) == 0 && size == address_size);
    CHECK(target.v4.port[0] || target.v4.port[1]);
    CHECK(Fcntl(client, NONBLOCK, F_SETFL) == 0);
    rc = connect(client, &target.sa, address_size);
    CHECK(rc == -1 && (errno == EINPROGRESS || errno == ECONNREFUSED));
    if (rc == -1 && errno == EINPROGRESS) {
        CHECK(wait_event(client, POLLOUT));
        size = sizeof(value);
        CHECK(getsockopt(client, SOL_SOCKET, SO_ERROR, &value, &size) == 0 &&
              size == sizeof(value) && value == ECONNREFUSED);
    }
    size = sizeof(value);
    CHECK(getsockopt(client, SOL_SOCKET, SO_ERROR, &value, &size) == 0 && value == 0);

close_sockets:
    if (client >= 0)
        CHECK(close(client) == 0);
    if (bound >= 0)
        CHECK(close(bound) == 0);
}

void test_tcp_loopback(void)
{
    LOOPBACK_ADDRESS ip4 = {.v4 = {.family = PTOS_AF_INET, .address = {127, 0, 0, 1}}};
    LOOPBACK_ADDRESS ip6 = {.v6 = {.family = PTOS_AF_INET6, .address = {[15] = 1}}};

    ptest_begin("IPv4 TCP loopback sockets");
    tcp_roundtrip(PTOS_AF_INET, ip4, sizeof(ip4.v4), FALSE);
    refused_connect(PTOS_AF_INET, ip4, sizeof(ip4.v4));
    ptest_pass();
    ptest_begin("IPv6 TCP loopback sockets");
    tcp_roundtrip(PTOS_AF_INET6, ip6, sizeof(ip6.v6), TRUE);
    refused_connect(PTOS_AF_INET6, ip6, sizeof(ip6.v6));
    ptest_pass();
}
