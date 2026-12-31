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
#include "../../include/mintsignal.h"
#include "../../include/pclone.h"
#include "../../include/socket_abi.h"
#include "../../include/wait_admission_test.h"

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
    struct iovec vectors[] = {{send_buffer, 300}, {send_buffer + 300, 300}};
    struct msghdr message = {.msg_iov = vectors, .msg_iovlen = 2};
    unsigned chunk, total = 0;
    long sent, received;

    for (chunk = 0; chunk < 6; chunk++) {
        memset(send_buffer, 'A' + chunk, sizeof(send_buffer));
        CHECK(wait_event(client, POLLOUT));
        sent = sendmsg(client, &message, MSG_DONTWAIT);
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

static void stream_vectors(long sender, long receiver)
{
    char too_long[512], first[2], second[3];
    struct iovec send_iov[] = {{too_long, sizeof(too_long)}, {(void *)1, 1}};
    struct iovec recv_iov[] = {{first, sizeof(first)}, {second, sizeof(second)}};
    struct msghdr out = {.msg_iov = send_iov, .msg_iovlen = 2};
    struct msghdr in = {.msg_iov = recv_iov, .msg_iovlen = 2};

    CHECK(sendmsg(sender, &out, 0) == -1 && errno == EFAULT);
    send_iov[0] = (struct iovec){"ab", 2};
    send_iov[1] = (struct iovec){"cde", 3};
    CHECK(sendmsg(sender, &out, 0) == 5);
    CHECK(wait_event(receiver, POLLIN));
    recv_iov[1].iov_base = (void *)1;
    CHECK(recvmsg(receiver, &in, MSG_DONTWAIT) == -1 && errno == EFAULT);
    recv_iov[1].iov_base = second;
    CHECK(recvmsg(receiver, &in, MSG_PEEK | MSG_DONTWAIT) == 5 && in.msg_flags == 0);
    CHECK(!memcmp(first, "ab", 2) && !memcmp(second, "cde", 3));
    in.msg_iovlen = 1;
    CHECK(recvmsg(receiver, &in, MSG_DONTWAIT) == 2 && in.msg_flags == 0);
    in.msg_iov = recv_iov + 1;
    CHECK(recvmsg(receiver, &in, MSG_DONTWAIT) == 3 && !memcmp(second, "cde", 3));
    in.msg_iov = NULL;
    in.msg_iovlen = 0;
    CHECK(recvmsg(receiver, &in, MSG_DONTWAIT) == 0 && in.msg_flags == 0);
}

#ifdef TEST_WITH_SIGNALS
static volatile unsigned caught_pipe;

static void catch_pipe(long signal)
{
    if (signal == MINT_SIGPIPE)
        caught_pipe++;
}
#endif

static void check_broken_pipe(long fd)
{
#ifdef TEST_WITH_SIGNALS
    MINT_SIGACTION action = {.handler = (unsigned long)catch_pipe}, previous;
    const unsigned long bit = 1UL << MINT_SIGPIPE;
    long mask;
    unsigned attempts;

    caught_pipe = 0;
    if (Psigaction(MINT_SIGPIPE, &action, &previous) != 0) {
        ptest_assert_msg(0, "unable to install SIGPIPE handler");
        return;
    }
    mask = Psigblock(bit);
    CHECK(!(Psigpending() & bit));
#endif
    CHECK(send(fd, "!", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE);
#ifdef TEST_WITH_SIGNALS
    CHECK(!(Psigpending() & bit));
    CHECK(send(fd, "!", 1, 0) == -1 && errno == EPIPE);
    CHECK((Psigpending() & bit) && caught_pipe == 0);
    Psigsetmask(mask & ~bit);
    for (attempts = 0; attempts < 10 && !caught_pipe; attempts++)
        Fpoll_time64(NULL, 0, 10);
    CHECK(caught_pipe == 1);
    Psigsetmask(mask);
    CHECK(Psigaction(MINT_SIGPIPE, &previous, NULL) == 0);
#endif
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
    stream_vectors(client, accepted);
    CHECK(write(client, "ping", 4) == 4);
    CHECK(wait_event(accepted, POLLIN));
    CHECK(recv(accepted, data, 1, MSG_PEEK | MSG_DONTWAIT) == 1 && data[0] == 'p');
    CHECK(recv(accepted, data, 2, MSG_DONTWAIT) == 2 && !memcmp(data, "pi", 2));
    CHECK(recv(accepted, data, sizeof(data), MSG_DONTWAIT) == 2 && !memcmp(data, "ng", 2));
    check_stream_window(client, accepted);
    CHECK(shutdown(client, SHUT_WR) == 0);
    check_broken_pipe(client);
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

#define WAITER_STACK 32768L

typedef enum { WAIT_ACCEPT, WAIT_RECV, WAIT_SEND } WAIT_OPERATION;

typedef struct {
    WAIT_OPERATION operation;
    long fd;
    volatile BOOL started, done;
    long result;
    char byte;
} TCP_WAITER;

typedef struct {
    long listener, client, accepted, stack;
    LOOPBACK_ADDRESS target;
    socklen_t address_size;
} TCP_CONNECTION;

#if defined(__m68k__) && defined(__FASTCALL__)
__attribute__((__cdecl__))
#endif
static void blocking_call(void *argument)
{
    TCP_WAITER *waiter = argument;

    waiter->started = TRUE;
    switch (waiter->operation) {
    case WAIT_ACCEPT:
        waiter->result = Faccept(waiter->fd, NULL, NULL);
        break;
    case WAIT_RECV:
        waiter->result = Frecvfrom(waiter->fd, &waiter->byte, 1, 0, NULL, NULL);
        break;
    case WAIT_SEND:
        waiter->result = Fsendto(waiter->fd, "W", 1, MSG_NOSIGNAL, NULL, 0);
        break;
    }
    waiter->done = TRUE;
}

static BOOL wait_for_admission(const TCP_WAITER *waiter, long tid)
{
#ifdef TEST_WITH_CUIS_WAIT_TEST
    unsigned attempt;

    /* The existing scheduler probe distinguishes cancelable waits from
     * the short, uninterruptible command handoff inside a send. */
    for (attempt = 0; attempt < 200 && !waiter->done; attempt++) {
        if (Pclone(tid, KSCHED_TEST_WAIT_ADMISSION) == 1)
            return TRUE;
        Fpoll_time64(NULL, 0, 5);
    }
    return FALSE;
#else
    unsigned attempt;

    (void)tid;
    for (attempt = 0; attempt < 200 && !waiter->started; attempt++)
        Fpoll_time64(NULL, 0, 5);
    /* The peer has made no progress. Give the started call a timer
     * interval to enter the syscall on profiles without the probe. */
    Fpoll_time64(NULL, 0, 40);
    return waiter->started && !waiter->done;
#endif
}

static BOOL wait_for_completion(const TCP_WAITER *waiter)
{
    unsigned attempt;

    for (attempt = 0; attempt < 200 && !waiter->done; attempt++)
        Fpoll_time64(NULL, 0, 5);
    return waiter->done;
}

static BOOL relieve_backpressure(long receiver)
{
    char body[512];
    long total = 0;

    while (total < 2048) {
        long length;

        if (!wait_event(receiver, POLLIN))
            return FALSE;
        length = recv(receiver, body, sizeof(body), MSG_DONTWAIT);
        if (length <= 0)
            return FALSE;
        total += length;
    }
    return TRUE;
}

static BOOL advance_peer(TCP_CONNECTION *connection, WAIT_OPERATION operation)
{
    switch (operation) {
    case WAIT_ACCEPT:
        return connect(connection->client, &connection->target.sa, connection->address_size) == 0;
    case WAIT_RECV:
        return send(connection->client, "R", 1, MSG_DONTWAIT) == 1;
    case WAIT_SEND:
        return relieve_backpressure(connection->accepted);
    }
    return FALSE;
}

#ifdef TEST_WITH_SIGNALS
static volatile unsigned caught_usr1;

static void catch_usr1(long signal)
{
    if (signal == MINT_SIGUSR1)
        caught_usr1++;
}
#endif

static long launch_waiter(TCP_WAITER *waiter, long stack)
{
    struct ptos_clone_args args = {
        .flags = CLONE_VM | CLONE_SAME_PROCESS,
        .entry = blocking_call,
        .argument = waiter,
        .stack_base = (void *)stack,
        .stack_size = WAITER_STACK
    };

    return Pclone(&args, sizeof(args));
}

static long run_blocking_call(TCP_CONNECTION *connection, WAIT_OPERATION operation, BOOL interrupt)
{
    TCP_WAITER waiter = {.operation = operation};
    long *fd, tid;
    int32_t status = -1;
    BOOL complete;
#ifdef TEST_WITH_SIGNALS
    long mask = 0;
#endif

    switch (operation) {
    case WAIT_ACCEPT: fd = &connection->listener; break;
    case WAIT_RECV: fd = &connection->accepted; break;
    default: fd = &connection->client; break;
    }
    waiter.fd = *fd;
    tid = launch_waiter(&waiter, connection->stack);
    CHECK(tid > 0);
    if (tid <= 0)
        return -1;
#ifdef TEST_WITH_SIGNALS
    if (interrupt) {
        /* Only the newly cloned waiter may claim the process signal. */
        mask = Psigblock(1UL << MINT_SIGUSR1);
        caught_usr1 = 0;
    }
#endif
    CHECK(wait_for_admission(&waiter, tid));
#ifdef TEST_WITH_SIGNALS
    if (interrupt && !waiter.done) {
        CHECK(Pkill(Pgetpid(), MINT_SIGUSR1) == 0);
        CHECK(wait_for_completion(&waiter));
    }
#endif
    /* Release the peer even if signal interruption regressed so teardown
     * can reap the thread and the failure appears in the suite log. */
    if (!waiter.done)
        CHECK(advance_peer(connection, operation));
    complete = wait_for_completion(&waiter);
    CHECK(complete);
    if (!complete) {
        CHECK(close(*fd) == 0);
        *fd = -1;
    }
    CHECK(Pthjoin(tid, &status) == 0 && status == 0);
#ifdef TEST_WITH_SIGNALS
    if (interrupt) {
        CHECK(waiter.result == -EINTR && caught_usr1 == 1);
        Psigsetmask(mask);
        if (operation == WAIT_ACCEPT && waiter.result >= 0)
            CHECK(close(waiter.result) == 0);
    }
#else
    (void)interrupt;
#endif
    if (!interrupt && operation == WAIT_RECV)
        CHECK(waiter.result == 1 && waiter.byte == 'R');
    return waiter.result;
}

static void run_concurrent_sends(TCP_CONNECTION *connection)
{
    TCP_WAITER senders[2] = {
        {.operation = WAIT_SEND, .fd = connection->client},
        {.operation = WAIT_SEND, .fd = connection->client}
    };
    long extra_stack = Malloc(WAITER_STACK);
    long stacks[2] = {connection->stack, extra_stack};
    long tids[2];
    BOOL complete = TRUE;
    unsigned i;

    CHECK(extra_stack > 0);
    if (extra_stack <= 0)
        return;
    for (i = 0; i < 2; i++) {
        tids[i] = launch_waiter(&senders[i], stacks[i]);
        CHECK(tids[i] > 0);
        if (tids[i] > 0)
            CHECK(wait_for_admission(&senders[i], tids[i]));
    }
    CHECK(relieve_backpressure(connection->accepted));
    for (i = 0; i < 2; i++)
        if (tids[i] > 0 && !wait_for_completion(&senders[i]))
            complete = FALSE;
    CHECK(complete);
    if (!complete) {
        CHECK(close(connection->client) == 0);
        connection->client = -1;
    }
    for (i = 0; i < 2; i++) {
        int32_t status = -1;

        if (tids[i] > 0) {
            CHECK(Pthjoin(tids[i], &status) == 0 && status == 0);
            CHECK(senders[i].result == 1);
        }
    }
    CHECK(Mfree((void *)extra_stack) == 0);
}

static BOOL fill_send_window(long fd)
{
    char data[512];
    POLLFD poll = {.fd = fd, .events = POLLOUT};
    unsigned attempt;
    long total = 0;

    memset(data, 'F', sizeof(data));
    for (attempt = 0; attempt < 32; attempt++) {
        long length = send(fd, data, sizeof(data), MSG_DONTWAIT);

        if (length > 0) {
            total += length;
        } else if (length == -1 && errno == EAGAIN) {
            /* Give delayed ACKs time to clear transient send pressure.
             * The peer deliberately reads nothing until send has blocked. */
            long ready = Fpoll_time64(&poll, 1, 400);

            if (ready <= 0)
                return ready == 0 && total >= 2048;
        } else {
            return FALSE;
        }
    }
    return FALSE;
}

static void blocking_streams(int family, LOOPBACK_ADDRESS loopback, socklen_t address_size)
{
    TCP_CONNECTION connection = {.accepted = -1, .target = loopback, .address_size = address_size};
    socklen_t size = sizeof(connection.target);
    BOOL listening, full;
#ifdef TEST_WITH_SIGNALS
    MINT_SIGACTION action = {.handler = (unsigned long)catch_usr1}, previous;
    BOOL signal_ready;
    long mask;
#endif

    connection.listener = socket(family, SOCK_STREAM, 0);
    connection.client = socket(family, SOCK_STREAM, 0);
    connection.stack = Malloc(WAITER_STACK);
    CHECK(connection.listener >= 0 && connection.client >= 0 && connection.stack > 0);
    if (connection.listener < 0 || connection.client < 0 || connection.stack <= 0)
        goto close_sockets;
    listening = bind(connection.listener, &loopback.sa, address_size) == 0 &&
        getsockname(connection.listener, &connection.target.sa, &size) == 0 &&
        size == address_size && listen(connection.listener, 1) == 0;
    CHECK(listening);
    if (!listening)
        goto close_sockets;
#ifdef TEST_WITH_SIGNALS
    signal_ready = Psigaction(MINT_SIGUSR1, &action, &previous) == 0;
    CHECK(signal_ready);
    mask = Psigblock(0);
    Psigsetmask(mask & ~(1UL << MINT_SIGUSR1));
    if (signal_ready)
        run_blocking_call(&connection, WAIT_ACCEPT, TRUE);
#endif
    if (connection.listener >= 0)
        connection.accepted = run_blocking_call(&connection, WAIT_ACCEPT, FALSE);
    CHECK(connection.accepted >= 0);
    if (connection.accepted < 0)
        goto restore_signals;
#ifdef TEST_WITH_SIGNALS
    if (signal_ready)
        run_blocking_call(&connection, WAIT_RECV, TRUE);
#endif
    if (connection.accepted >= 0)
        run_blocking_call(&connection, WAIT_RECV, FALSE);
    if (connection.accepted < 0)
        goto restore_signals;
    full = fill_send_window(connection.client);
    CHECK(full);
    if (full) {
#ifdef TEST_WITH_SIGNALS
        if (signal_ready)
            run_blocking_call(&connection, WAIT_SEND, TRUE);
#endif
        if (connection.client >= 0)
            run_concurrent_sends(&connection);
    }

restore_signals:
#ifdef TEST_WITH_SIGNALS
    Psigsetmask(mask);
    if (signal_ready)
        CHECK(Psigaction(MINT_SIGUSR1, &previous, NULL) == 0);
#endif
close_sockets:
    if (connection.accepted >= 0)
        CHECK(close(connection.accepted) == 0);
    if (connection.client >= 0)
        CHECK(close(connection.client) == 0);
    if (connection.listener >= 0)
        CHECK(close(connection.listener) == 0);
    if (connection.stack > 0)
        CHECK(Mfree((void *)connection.stack) == 0);
}

void test_tcp_loopback(void)
{
    LOOPBACK_ADDRESS ip4 = {.v4 = {.family = PTOS_AF_INET, .address = {127, 0, 0, 1}}};
    LOOPBACK_ADDRESS ip6 = {.v6 = {.family = PTOS_AF_INET6, .address = {[15] = 1}}};

    ptest_begin("IPv4 TCP loopback sockets");
    tcp_roundtrip(PTOS_AF_INET, ip4, sizeof(ip4.v4), FALSE);
    refused_connect(PTOS_AF_INET, ip4, sizeof(ip4.v4));
    blocking_streams(PTOS_AF_INET, ip4, sizeof(ip4.v4));
    ptest_pass();
    ptest_begin("IPv6 TCP loopback sockets");
    tcp_roundtrip(PTOS_AF_INET6, ip6, sizeof(ip6.v6), TRUE);
    refused_connect(PTOS_AF_INET6, ip6, sizeof(ip6.v6));
    blocking_streams(PTOS_AF_INET6, ip6, sizeof(ip6.v6));
    ptest_pass();
}
