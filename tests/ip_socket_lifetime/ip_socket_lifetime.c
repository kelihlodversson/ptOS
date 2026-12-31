/* IP socket descriptor lifetime across process transitions. GPL version 2 or later. */
#include "test.h"
#include "../launch.h"
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/poll.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../include/mintsignal.h"
#include "../../include/socket_abi.h"

#define KEEP_FD 0x8000L
#define EXEC_FD 0x8001L
#define FORK_FD 0x8002L
#define WAIT_MS 5000UL
#define REAP_MS 1000UL
/* Four cases, each allowing eight socket/child waits and a bounded reap. */
#define WORKER_WAIT_MS (4UL * (8UL * WAIT_MS + REAP_MS))
#ifndef ECONNRESET
#define ECONNRESET 316  /* GEMDOS socket error, missing in the current ptLibc header. */
#endif
#define CHECK(expr) ptest_assert_msg((expr), #expr)

typedef union {
    struct sockaddr generic;
    PTOS_SOCKADDR_IN ipv4;
    PTOS_SOCKADDR_IN6 ipv6;
} LOOPBACK;

void test_ip_socket_lifetime(void);
void ip_socket_lifetime_run(void);
int ip_socket_lifetime_exec(int type);

static int wait_read(long fd)
{
    POLLFD event = {.fd = fd, .events = POLLIN};

    return Fpoll_time64(&event, 1, WAIT_MS) == 1 && (event.revents & POLLIN);
}

static long poll_child(long child, unsigned long timeout_ms)
{
    unsigned long elapsed;

    for (elapsed = 0;; elapsed += 50) {
        long result = Pwaitpid(child, 1, 0);

        if (result || elapsed >= timeout_ms)
            return result;
        Fpoll_time64(NULL, 0, 50);
    }
}

static long wait_child(long child, unsigned long timeout_ms)
{
    long result;

    if (child <= 0)
        return child;
    result = poll_child(child, timeout_ms);
    if (result)
        return result;
    Pkill(child, MINT_SIGKILL);
    poll_child(child, REAP_MS);
    return -ETIMEDOUT;
}

static int receive_byte(long fd, char expected)
{
    char value;

    return wait_read(fd) && recv(fd, &value, 1, MSG_DONTWAIT) == 1 && value == expected;
}

int ip_socket_lifetime_exec(int type)
{
    LONG socket_type;
    socklen_t length = sizeof(socket_type);
    long flags;
    char value;

    if (Fcntl(EXEC_FD, 0, F_GETFD) != -EBADF || Fcntl(FORK_FD, 0, F_GETFD) != -EBADF ||
        Fcntl(KEEP_FD, 0, F_GETFD) != 0)
        return 1;
    flags = Fcntl(KEEP_FD, 0, F_GETFL);
    if (flags < 0 || !(flags & O_NONBLOCK) || Fcntl(KEEP_FD, 0, F_SETFL))
        return 2;
    if (getsockopt(KEEP_FD, SOL_SOCKET, SO_TYPE, &socket_type, &length) ||
        length != sizeof(socket_type) || socket_type != type)
        return 3;
    if (recv(KEEP_FD, &value, 1, MSG_DONTWAIT) != 1 || value != 'I')
        return 4;
    if (send(KEEP_FD, "E", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1)
        return 5;
    return close(KEEP_FD) != 0 ? 6 : 0;
}

static int connect_pair(unsigned family, int type, long *peer, long *endpoint)
{
    LOOPBACK address = {.ipv4 = {.family = AF_INET, .address = {127, 0, 0, 1}}};
    socklen_t size = sizeof(address.ipv4);
    socklen_t length;
    long bound, rc;
    int result = 0;

    if (family == PTOS_AF_INET6) {
        address = (LOOPBACK){.ipv6 = {.family = PTOS_AF_INET6, .address = {[15] = 1}}};
        size = sizeof(address.ipv6);
    }
    bound = socket(family, type, 0);
    *peer = socket(family, type, 0);
    if (bound < 0 || *peer < 0)
        goto done;
    length = size;
    if (bind(bound, &address.generic, size) || getsockname(bound, &address.generic, &length) ||
        length != size)
        goto done;
    if (type == SOCK_STREAM && (Fcntl(bound, O_NONBLOCK, F_SETFL) || listen(bound, 1)))
        goto done;
    if (Fcntl(*peer, O_NONBLOCK, F_SETFL))
        goto done;
    rc = connect(*peer, &address.generic, size);
    if (rc && (type != SOCK_STREAM || errno != EINPROGRESS))
        goto done;

    if (type == SOCK_STREAM) {
        if (!wait_read(bound))
            goto done;
        *endpoint = accept(bound, NULL, NULL);
        result = *endpoint >= 0;
    } else {
        length = size;
        if (!getsockname(*peer, &address.generic, &length) && length == size &&
            !connect(bound, &address.generic, size)) {
            *endpoint = bound;
            bound = -1;
            result = 1;
        }
    }
done:
    if (bound >= 0)
        close(bound);
    return result;
}

static void descriptor_lifetime(unsigned family, int type)
{
    const char *role = type == SOCK_STREAM ? "--ip-exec-tcp" : "--ip-exec-udp";
    long peer = -1, original = -1, duplicate = -1, replacement = -1, child, status, flags;
    POLLFD empty[] = {
        {.fd = EXEC_FD, .events = POLLIN},
        {.fd = FORK_FD, .events = POLLIN},
    };
    LOOPBACK address, udp_name;
    socklen_t length, udp_length = sizeof(udp_name);

    if (!connect_pair(family, type, &peer, &original)) {
        ptest_assert_msg(0, "could not connect a loopback socket pair");
        goto done;
    }
    flags = Fcntl(original, 0, F_GETFD);
    CHECK(flags >= 0 && (flags & FD_CLOEXEC));
    duplicate = Fdup(original);
    CHECK(duplicate >= 0);
    if (duplicate < 0)
        goto done;
    if (Fforce(KEEP_FD, duplicate) || Fforce(EXEC_FD, duplicate) || Fforce(FORK_FD, duplicate)) {
        ptest_assert_msg(0, "could not duplicate the socket into the native descriptor range");
        goto done;
    }
    CHECK(Fcntl(KEEP_FD, 0, F_SETFD) == 0);
    CHECK(Fcntl(EXEC_FD, FD_CLOEXEC, F_SETFD) == 0);
    CHECK(Fcntl(FORK_FD, FD_CLOFORK, F_SETFD) == 0);
    CHECK(Fcntl(duplicate, O_NONBLOCK, F_SETFL) == 0);
    flags = Fcntl(KEEP_FD, 0, F_GETFL);
    CHECK(flags >= 0 && (flags & O_NONBLOCK));
    flags = Fcntl(original, 0, F_GETFL);
    CHECK(flags >= 0 && (flags & O_NONBLOCK));
    CHECK(close(duplicate) == 0);
    duplicate = -1;
    CHECK(close(original) == 0);
    original = -1;

    if (send(peer, "I", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1 || !wait_read(KEEP_FD)) {
        ptest_assert_msg(0, "the socket did not queue a payload before fork");
        goto done;
    }
    child = Pfork();
    if (child == 0) {
        if (Fcntl(FORK_FD, 0, F_GETFD) != -EBADF ||
            Fcntl(EXEC_FD, 0, F_GETFD) != FD_CLOEXEC || Fcntl(KEEP_FD, 0, F_GETFD) != 0)
            Pterm(10);
        flags = Fcntl(EXEC_FD, 0, F_GETFL);
        if (flags < 0 || !(flags & O_NONBLOCK))
            Pterm(11);
        test_launch(200, "C:\\RUNTESTS.TOS", role);
        Pterm(12);
    }
    status = wait_child(child, WAIT_MS);
    if (child <= 0 || status != (long)((unsigned long)child << 16)) {
        static const char *const errors[] = {
            "socket worker failed to exit cleanly",
            "close-on-fork or close-on-exec binding survived exec",
            "nonblocking status did not survive exec or could not be cleared",
            "inherited descriptor did not retain its socket type",
            "the new image could not receive the queued payload",
            "the new image could not send through the inherited socket",
            "the new image could not close the inherited socket",
        };
        unsigned code = status > 0 ? status & 0xffffL : 0;

        ptest_assert_msg(0, code < sizeof(errors) / sizeof(errors[0]) ? errors[code] :
                        "fork or exec did not preserve the expected IP socket bindings");
        goto done;
    }

    CHECK(Fcntl(FORK_FD, 0, F_GETFD) == FD_CLOFORK);
    CHECK(Fcntl(EXEC_FD, 0, F_GETFD) == FD_CLOEXEC);
    flags = Fcntl(KEEP_FD, 0, F_GETFL);
    CHECK(flags >= 0 && !(flags & O_NONBLOCK));
    if (!receive_byte(peer, 'E')) {
        ptest_assert_msg(0, "the replacement image did not reply through the inherited socket");
        goto done;
    }
    CHECK(Fcntl(FORK_FD, O_NONBLOCK, F_SETFL) == 0);
    flags = Fcntl(FORK_FD, 0, F_GETFL);
    CHECK(flags >= 0 && (flags & O_NONBLOCK));
    CHECK(close(KEEP_FD) == 0);
    CHECK(close(EXEC_FD) == 0);
    CHECK(Fcntl(KEEP_FD, 0, F_GETFD) == -EBADF && Fcntl(EXEC_FD, 0, F_GETFD) == -EBADF);
    if (send(peer, "B", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1 || !receive_byte(FORK_FD, 'B') ||
        send(peer, "R", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1 || !wait_read(FORK_FD)) {
        ptest_assert_msg(0, "the last alias did not retain the live socket and receive queue");
        goto done;
    }
    if (type == SOCK_DGRAM && getsockname(FORK_FD, &udp_name.generic, &udp_length)) {
        ptest_assert_msg(0, "could not obtain the original UDP endpoint");
        goto done;
    }
    CHECK(close(FORK_FD) == 0);
    if (Fcntl(KEEP_FD, 0, F_GETFD) != -EBADF || Fcntl(FORK_FD, 0, F_GETFD) != -EBADF) {
        ptest_assert_msg(0, "a closed descriptor remained bound");
        goto done;
    }
    if (type == SOCK_STREAM) {
        char value;
        long received;

        CHECK(wait_read(peer));
        received = recv(peer, &value, 1, MSG_DONTWAIT);
        CHECK(received == 0 || (received == -1 && errno == ECONNRESET));
    }
    replacement = socket(family, type, 0);
    CHECK(replacement >= 0);
    if (replacement >= 0) {
        if (type == SOCK_DGRAM && bind(replacement, &udp_name.generic, udp_length)) {
            ptest_assert_msg(0, "the released UDP endpoint could not be rebound");
            goto done;
        }
        if (Fforce(EXEC_FD, replacement) || Fforce(FORK_FD, replacement)) {
            ptest_assert_msg(0, "the fresh socket could not reuse the flagged descriptors");
            goto done;
        }
        CHECK(Fcntl(EXEC_FD, 0, F_GETFD) == 0 && Fcntl(FORK_FD, 0, F_GETFD) == 0);
        flags = Fcntl(EXEC_FD, 0, F_GETFL);
        CHECK(flags >= 0 && !(flags & O_NONBLOCK));
        length = sizeof(address);
        CHECK(getpeername(EXEC_FD, &address.generic, &length) == -1 && errno == ENOTCONN);
        CHECK(Fpoll_time64(empty, sizeof(empty) / sizeof(empty[0]), 0) == 0);
        if (type == SOCK_DGRAM) {
            char value;

            CHECK(send(peer, "N", 1, MSG_NOSIGNAL | MSG_DONTWAIT) == 1);
            CHECK(Fpoll_time64(empty, sizeof(empty) / sizeof(empty[0]), WAIT_MS) == 2 &&
                  empty[0].revents == POLLIN && empty[1].revents == POLLIN);
            CHECK(recv(FORK_FD, &value, 1, MSG_DONTWAIT) == 1 && value == 'N');
            CHECK(Fpoll_time64(empty, sizeof(empty) / sizeof(empty[0]), 0) == 0);
        }
    }
done:
    close(KEEP_FD);
    close(EXEC_FD);
    close(FORK_FD);
    if (replacement >= 0)
        close(replacement);
    if (duplicate >= 0)
        close(duplicate);
    if (original >= 0)
        close(original);
    if (peer >= 0)
        close(peer);
}

void ip_socket_lifetime_run(void)
{
    ptest_begin("IPv4 UDP descriptor lifetime across fork and exec");
    descriptor_lifetime(AF_INET, SOCK_DGRAM);
    ptest_pass();

    ptest_begin("IPv6 UDP descriptor lifetime across fork and exec");
    descriptor_lifetime(PTOS_AF_INET6, SOCK_DGRAM);
    ptest_pass();

    ptest_begin("IPv4 TCP descriptor lifetime across fork and exec");
    descriptor_lifetime(AF_INET, SOCK_STREAM);
    ptest_pass();

    ptest_begin("IPv6 TCP descriptor lifetime across fork and exec");
    descriptor_lifetime(PTOS_AF_INET6, SOCK_STREAM);
    ptest_pass();
}

void test_ip_socket_lifetime(void)
{
    long child, status;

    /* Keep the fork worker's COW mappings out of the main harness. */
    ptest_log_flush();
    child = test_launch(100, "C:\\RUNTESTS.TOS", "--ip-lifetime");
    status = wait_child(child, WORKER_WAIT_MS);
    ptest_begin("IP socket lifetime worker");
    CHECK(child > 0 && status == (long)((unsigned long)child << 16));
    ptest_pass();
}
