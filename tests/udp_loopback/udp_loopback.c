/* Exercise UDP loopback through the native and legacy descriptor ABIs. */
#include "test.h"
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/osbind.h>
#include <mint/poll.h>
#include <mint/socket.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../include/socket_abi.h"

typedef union {
    struct sockaddr sa;
    PTOS_SOCKADDR_IN v4;
    PTOS_SOCKADDR_IN6 v6;
} LOOPBACK_ADDRESS;

void test_udp_loopback(void);

#define CHECK(expr) ptest_assert_msg((expr), #expr)

static void datagram_vectors(long sender, long receiver, LOOPBACK_ADDRESS *target,
                             const LOOPBACK_ADDRESS *source, socklen_t address_size)
{
    LOOPBACK_ADDRESS peer = {0};
    char first[2], second[1], oversize[1201];
    struct iovec send_iov[] = {{"ab", 2}, {NULL, 0}, {"cde", 3}};
    struct iovec recv_iov[] = {{first, sizeof(first)}, {NULL, 0}, {second, sizeof(second)}};
    struct msghdr out = {.msg_name = target, .msg_namelen = address_size,
                         .msg_iov = send_iov, .msg_iovlen = 3};
    struct msghdr in = {.msg_name = &peer, .msg_namelen = sizeof(peer),
                        .msg_iov = recv_iov, .msg_iovlen = 3};
    struct mint_msghdr raw_send = {.msg_name = target, .msg_namelen = address_size,
                                  .msg_iov = send_iov, .msg_iovlen = 3};
    struct {
        struct mint_msghdr message;
        uint32_t guard;
    } raw_recv = {.message = {.msg_iov = recv_iov, .msg_iovlen = 3}, .guard = 0x5a5a5a5a};
    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int32_t))];
    } control;
    struct cmsghdr rights = {CMSG_LEN(sizeof(int32_t)), SOL_SOCKET, SCM_RIGHTS};
    int32_t descriptor = sender;
    POLLFD ready = {.fd = receiver, .events = POLLIN};
    long alias;

    memcpy(control.bytes, &rights, sizeof(rights));
    memcpy(control.bytes + CMSG_LEN(0), &descriptor, sizeof(descriptor));
    out.msg_control = control.bytes;
    out.msg_controllen = sizeof(control.bytes);
    CHECK(sendmsg(sender, &out, 0) == -1 && errno == EOPNOTSUPP);
    CHECK(Fpoll_time64(&ready, 1, 0) == 0);
    out.msg_control = NULL;
    out.msg_controllen = 0;
    send_iov[0] = (struct iovec){oversize, sizeof(oversize)};
    CHECK(sendmsg(sender, &out, 0) == -1 && errno == EMSGSIZE);
    send_iov[0] = (struct iovec){"ab", 2};
    CHECK(sendmsg(sender, &out, 0) == 5);
    CHECK(Fpoll_time64(&ready, 1, 1000) == 1 && ready.revents == POLLIN);
    recv_iov[2].iov_base = (void *)1;
    CHECK(recvmsg(receiver, &in, MSG_DONTWAIT) == -1 && errno == EFAULT);
    recv_iov[2].iov_base = second;
    in.msg_control = control.bytes;
    in.msg_controllen = sizeof(control.bytes);
    memset(control.bytes, 0x5a, sizeof(control.bytes));
    CHECK(recvmsg(receiver, &in, MSG_PEEK | MSG_DONTWAIT | MSG_CMSG_CLOEXEC) == 3);
    CHECK(in.msg_namelen == address_size && !memcmp(&peer, source, address_size));
    CHECK(in.msg_flags == MSG_TRUNC && in.msg_controllen == 0 && control.bytes[0] == 0x5a);
    CHECK(!memcmp(first, "ab", 2) && second[0] == 'c');
    in.msg_namelen = 2;
    CHECK(recvmsg(receiver, &in, MSG_TRUNC | MSG_DONTWAIT) == 5 && in.msg_flags == MSG_TRUNC);
    CHECK(in.msg_namelen == address_size && Fpoll_time64(&ready, 1, 0) == 0);

    alias = Fdup(receiver);
    CHECK(alias >= 0 && alias <= 32767);
    if (alias >= 0) {
        if (alias <= 32767) {
            CHECK(trap_1_wwll(GEMDOS_FSENDMSG, (short)sender, (long)&raw_send, 0) == 5);
            CHECK(Fpoll_time64(&ready, 1, 1000) == 1);
            CHECK(trap_1_wwll(GEMDOS_FRECVMSG, (short)alias, (long)&raw_recv.message, MSG_DONTWAIT) == 3);
            CHECK(raw_recv.message.msg_namelen == 0 && raw_recv.message.msg_accrightslen == 0 &&
                  raw_recv.guard == 0x5a5a5a5a);
        }
        CHECK(close(alias) == 0);
    }

    out.msg_iov = in.msg_iov = NULL;
    out.msg_iovlen = in.msg_iovlen = 0;
    CHECK(sendmsg(sender, &out, 0) == 0);
    CHECK(Fpoll_time64(&ready, 1, 1000) == 1 && ready.revents == POLLIN);
    CHECK(recvmsg(receiver, &in, MSG_DONTWAIT) == 0 && in.msg_flags == 0);
    CHECK(Fpoll_time64(&ready, 1, 0) == 0);
}

static void connected_local_name(int family, LOOPBACK_ADDRESS loopback,
                                 socklen_t address_size, BOOL wildcard_bind)
{
    LOOPBACK_ADDRESS local = {0}, peer = loopback, wildcard;
    socklen_t size = sizeof(local);
    long fd = socket(family, SOCK_DGRAM, 0);

    CHECK(fd >= 0);
    if (fd < 0)
        return;
    memset(&wildcard, 0, sizeof(wildcard));
    wildcard.v4.family = family;
    if (wildcard_bind)
        CHECK(bind(fd, &wildcard.sa, address_size) == 0);
    CHECK(getsockname(fd, &local.sa, &size) == 0 && size == address_size);
    CHECK((local.v4.port[0] || local.v4.port[1]) == wildcard_bind);
    memcpy(wildcard.v4.port, local.v4.port, sizeof(wildcard.v4.port));
    CHECK(!memcmp(&local, &wildcard, address_size));

    peer.v4.port[1] = 9;
    CHECK(connect(fd, &peer.sa, address_size) == 0);
    size = sizeof(local);
    CHECK(getsockname(fd, &local.sa, &size) == 0 && size == address_size);
    CHECK(local.v4.port[0] || local.v4.port[1]);
    if (wildcard_bind)
        CHECK(!memcmp(local.v4.port, wildcard.v4.port, sizeof(local.v4.port)));
    memcpy(loopback.v4.port, local.v4.port, sizeof(loopback.v4.port));
    CHECK(!memcmp(&local, &loopback, address_size));
    CHECK(close(fd) == 0);
}

static void roundtrip(int family, LOOPBACK_ADDRESS loopback, socklen_t address_size)
{
    const int32_t high_fd = 0x8000;
    const char message[] = "udp";
    LOOPBACK_ADDRESS target = loopback, source = {0}, name = {0};
    socklen_t size;
    long sender, original;
    long result;
    unsigned i;
    POLLFD ready = { .fd = high_fd, .events = POLLIN };
    long type = 0;
    char buffer[sizeof(message)] = {0};

    sender = socket(family, SOCK_DGRAM, PTOS_IPPROTO_UDP);
    original = trap_1_wlll(GEMDOS_FSOCKET, family, SOCK_DGRAM, 0);
    CHECK(sender >= 0 && original >= 0);
    if (sender < 0 || original < 0)
        goto close_original;
    result = Fforce(high_fd, original);
    CHECK(result == 0);
    if (result != 0)
        goto close_original;
    CHECK(close(original) == 0);
    original = -1;

    size = sizeof(type);
    CHECK(getsockopt(high_fd, SOL_SOCKET, SO_TYPE, &type, &size) == 0 &&
          size == sizeof(type) && type == SOCK_DGRAM);
    CHECK(Fpoll_time64(&ready, 1, 0) == 0);
    CHECK(Frecvfrom(high_fd, buffer, -1, MSG_DONTWAIT, 0, 0) == -EINVAL);
    CHECK(recv(high_fd, buffer, sizeof(buffer), MSG_DONTWAIT) == -1 && errno == EAGAIN);
    CHECK(bind(high_fd, &target.sa, address_size) == 0);
    size = sizeof(target);
    CHECK(getsockname(high_fd, &target.sa, &size) == 0 && size == address_size);
    CHECK(target.v4.port[0] || target.v4.port[1]);
    CHECK(bind(high_fd, &target.sa, address_size) == -1 && errno == EINVAL);
    size = sizeof(name);
    CHECK(getpeername(sender, &name.sa, &size) == -1 && errno == ENOTCONN);

    CHECK(sendto(sender, message, sizeof(message), 0, &target.sa, address_size) == sizeof(message));
    CHECK(Fpoll_time64(&ready, 1, 1000) == 1 && ready.revents == POLLIN);
    size = sizeof(source);
    CHECK(recvfrom(high_fd, buffer, sizeof(buffer), MSG_PEEK | MSG_DONTWAIT,
                   &source.sa, &size) == sizeof(message) && !memcmp(buffer, message, sizeof(message)));
    CHECK(size == address_size && (source.v4.port[0] || source.v4.port[1]));
    size = sizeof(name);
    CHECK(getsockname(sender, &name.sa, &size) == 0 && size == address_size);
    memcpy(loopback.v4.port, name.v4.port, sizeof(loopback.v4.port));
    CHECK(!memcmp(&source, &loopback, address_size));
    CHECK(recv(high_fd, buffer, 1, MSG_TRUNC | MSG_DONTWAIT) == sizeof(message) && buffer[0] == 'u');
    CHECK(Fpoll_time64(&ready, 1, 0) == 0);

    datagram_vectors(sender, high_fd, &target, &source, address_size);

    CHECK(connect(sender, &target.sa, address_size) == 0);
    size = sizeof(name);
    CHECK(getpeername(sender, &name.sa, &size) == 0 && size == address_size &&
          !memcmp(&name, &target, address_size));
    CHECK(send(sender, message, 0, 0) == 0);
    CHECK(Fpoll_time64(&ready, 1, 1000) == 1 && ready.revents == POLLIN);
    CHECK(recv(high_fd, buffer, sizeof(buffer), MSG_DONTWAIT) == 0);
    CHECK(Fpoll_time64(&ready, 1, 0) == 0);
    CHECK(write(sender, message, sizeof(message)) == sizeof(message));
    CHECK(Fpoll_time64(&ready, 1, 1000) == 1 && ready.revents == POLLIN);
    if (ready.revents == POLLIN)
        CHECK(read(high_fd, buffer, sizeof(buffer)) == sizeof(message) &&
              !memcmp(buffer, message, sizeof(message)));
    for (i = 0; i < 5; i++) {
        char data = 'a' + i;

        CHECK(send(sender, &data, 1, 0) == 1);
    }
    for (i = 0; i < 4; i++)
        CHECK(recv(high_fd, buffer, 1, MSG_DONTWAIT) == 1 && buffer[0] == 'a' + i);
    CHECK(recv(high_fd, buffer, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    CHECK(send(sender, message, 1, 0) == 1);
    CHECK(recv(high_fd, buffer, 1, MSG_DONTWAIT) == 1 && buffer[0] == 'u');
    CHECK(close(high_fd) == 0);

close_original:
    if (original >= 0)
        CHECK(close(original) == 0);
    if (sender >= 0)
        CHECK(close(sender) == 0);
}

static void check_pcb_limit(void)
{
    long used[4] = {-1, -1, -1, -1};
    long extra;
    unsigned i, attempt;

    for (i = 0; i < 4; i++) {
        used[i] = socket((i & 1) ? PTOS_AF_INET6 : PTOS_AF_INET, SOCK_DGRAM, 0);
        CHECK(used[i] >= 0);
        if (used[i] < 0)
            goto done;
    }
    extra = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);
    CHECK(extra == -1 && errno == EMFILE);
    if (extra >= 0)
        close(extra);
    CHECK(close(used[0]) == 0);
    used[0] = -1;
    for (attempt = 0; attempt < 10; attempt++) {
        used[0] = socket(PTOS_AF_INET6, SOCK_DGRAM, 0);
        if (used[0] >= 0 || errno != EMFILE)
            break;
        Fpoll_time64(NULL, 0, 10);
    }
    CHECK(used[0] >= 0);
done:
    for (i = 0; i < 4; i++)
        if (used[i] >= 0)
            CHECK(close(used[i]) == 0);
}

void test_udp_loopback(void)
{
    LOOPBACK_ADDRESS ip4 = {.v4 = {.family = PTOS_AF_INET, .address = {127, 0, 0, 1}}};
    LOOPBACK_ADDRESS ip6 = {.v6 = {.family = PTOS_AF_INET6, .address = {[15] = 1}}};

    ptest_begin("IPv4 UDP loopback sockets");
    roundtrip(PTOS_AF_INET, ip4, sizeof(ip4.v4));
    connected_local_name(PTOS_AF_INET, ip4, sizeof(ip4.v4), FALSE);
    connected_local_name(PTOS_AF_INET, ip4, sizeof(ip4.v4), TRUE);
    ptest_pass();
    ptest_begin("IPv6 UDP loopback sockets");
    roundtrip(PTOS_AF_INET6, ip6, sizeof(ip6.v6));
    connected_local_name(PTOS_AF_INET6, ip6, sizeof(ip6.v6), FALSE);
    connected_local_name(PTOS_AF_INET6, ip6, sizeof(ip6.v6), TRUE);
    ptest_pass();
    ptest_begin("UDP PCB exhaustion and reuse");
    check_pcb_limit();
    ptest_pass();
}
