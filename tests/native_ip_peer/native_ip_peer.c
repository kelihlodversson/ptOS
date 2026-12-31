/* BSD socket exchanges with the Linux QEMU host peer. GPL version 2 or later. */
#include "test.h"
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../include/ip_interface_abi.h"

#define TCP_BYTES 8192
#define IO_TIMEOUT_MS 5000
#define CHECK(expr) ptest_assert_msg((expr), #expr)

typedef union {
    struct sockaddr sa;
    PTOS_SOCKADDR_IN v4;
    PTOS_SOCKADDR_IN6 v6;
} IP_ADDRESS;

void test_native_ip_peer(void);

static int ready(long fd, UWORD events)
{
    POLLFD wait = {.fd = fd, .events = events};

    return Fpoll_time64(&wait, 1, IO_TIMEOUT_MS) == 1 && (wait.revents & events);
}

static unsigned char sample(unsigned offset)
{
    return (unsigned char)(offset * 29 + offset / 251);
}

static int send_stream(long fd)
{
    unsigned char data[257];
    unsigned offset = 0;

    while (offset < TCP_BYTES) {
        unsigned i, size = TCP_BYTES - offset;
        long sent;

        if (size > sizeof(data))
            size = sizeof(data);
        for (i = 0; i < size; i++)
            data[i] = sample(offset + i);
        if (!ready(fd, POLLOUT))
            return 0;
        sent = send(fd, data, size, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent <= 0 || (unsigned long)sent > size)
            return 0;
        offset += sent;
    }
    return shutdown(fd, SHUT_WR) == 0;
}

static int receive_stream(long fd)
{
    unsigned char data[257];
    unsigned offset = 0;

    while (offset < TCP_BYTES) {
        unsigned i;
        long received;

        if (!ready(fd, POLLIN | POLLHUP))
            return 0;
        received = recv(fd, data, sizeof(data), MSG_DONTWAIT);
        if (received <= 0 || (unsigned long)received > TCP_BYTES - offset)
            return 0;
        for (i = 0; i < (unsigned long)received; i++)
            if (data[i] != (sample(offset + i) ^ 128))
                return 0;
        offset += received;
    }
    return ready(fd, POLLIN | POLLHUP) && recv(fd, data, 1, MSG_DONTWAIT) == 0;
}

static int exchange_datagram(long fd, unsigned size)
{
    unsigned char data[1104];
    unsigned i;

    for (i = 0; i < size; i++)
        data[i] = sample(i);
    if (send(fd, data, size, MSG_DONTWAIT) != (long)size || !ready(fd, POLLIN))
        return 0;
    if (recv(fd, data, sizeof(data), MSG_DONTWAIT) != (long)size)
        return 0;
    for (i = 0; i < size; i++)
        if (data[i] != (sample(i) ^ 128))
            return 0;
    return 1;
}

static void qualify_peer(const char *name, const IP_ADDRESS *peer, socklen_t size, int type)
{
    long fd, result;
    LONG error = -1;
    socklen_t error_size = sizeof(error);

    ptest_begin(name);
    fd = socket(peer->sa.sa_family, type, 0);
    CHECK(fd >= 0);
    if (fd < 0)
        goto done;
    if (Fcntl(fd, O_NONBLOCK, F_SETFL) != 0) {
        ptest_assert_msg(0, "unable to enable nonblocking I/O");
        goto done;
    }
    result = connect(fd, &peer->sa, size);
    if (result != 0 && (type != SOCK_STREAM || errno != EINPROGRESS ||
        !ready(fd, POLLOUT) ||
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_size) != 0 || error)) {
        ptest_assert_msg(0, "unable to connect to the Linux peer");
        goto done;
    }

    if (type == SOCK_STREAM) {
        CHECK(send_stream(fd));
        CHECK(receive_stream(fd));
    } else {
        CHECK(exchange_datagram(fd, 19));
        CHECK(exchange_datagram(fd, 1103));
    }
done:
    if (fd >= 0)
        close(fd);
    ptest_pass();
}

static int find_peer_interface(long fd, PTOS_IP_IF_CONFIG *nic)
{
    static const unsigned char peer_mac[] = {0x52, 0x54, 0, 0x12, 0x24, 0x02};

    /* MMIO and PCI can enumerate the two QEMU devices in different orders. */
    while (Fcntl(fd, (long)nic, PTOS_IP_IF_NEXT) == 0) {
        PTOS_MINT_IFREQ request = {0};

        if (strcmp(nic->name, "vnet"))
            continue;
        snprintf(request.name, sizeof(request.name), "vnet%d", nic->unit);
        if (Fcntl(fd, (long)&request, GEMDOS_SIOCGIFHWADDR) == 0 &&
            request.value.link.family == PTOS_MINT_AF_LINK &&
            request.value.link.length == sizeof(peer_mac) &&
            !memcmp(request.value.link.address, peer_mac, sizeof(peer_mac)))
            return 1;
    }
    return 0;
}

void test_native_ip_peer(void)
{
    static const char *const names[] = {
        "external IPv4 TCP", "external IPv4 UDP", "external IPv6 TCP", "external IPv6 UDP",
    };
    PTOS_IP_IF_CONFIG nic = {.version = PTOS_IP_IF_VERSION, .size = sizeof(nic)};
    PTOS_IP_IF_CONFIG config = {
        .version = PTOS_IP_IF_VERSION, .size = sizeof(config), .flags = PTOS_IP_IF_UP,
        .ipv4 = {198, 51, 100, 15}, .mask = {255, 255, 255, 0},
        .ipv6 = {0x20, 1, 0x0d, 0xb8, [5] = 1, [15] = 15},
    };
    IP_ADDRESS peer4 = {.v4 = {.family = AF_INET, .address = {198, 51, 100, 2}}};
    IP_ADDRESS peer6 = {.v6 = {.family = PTOS_AF_INET6, .address = {0x20, 1, 0x0d, 0xb8, [5] = 1, [15] = 2}}};
    unsigned char ports[8];
    FILE *file = fopen("C:\\IPPEER.DAT", "rb");
    unsigned i;
    long control = -1;

    /* Secondary boots have no Linux peer. The runner requires this suite's
     * four receipts for the primary production IP boot. */
    if (!file && errno == ENOENT)
        return;
    ptest_begin("external IP peer setup");
    if (!file) {
        ptest_fail("unable to open the Linux peer port file");
        return;
    }
    i = fread(ports, 1, sizeof(ports), file);
    if (i != sizeof(ports) || fgetc(file) != EOF || ferror(file)) {
        fclose(file);
        ptest_fail("invalid Linux peer port file");
        return;
    }
    fclose(file);

    control = socket(AF_INET, SOCK_DGRAM, 0);
    if (control < 0 || !find_peer_interface(control, &nic) || nic.flags != PTOS_IP_IF_CARRIER) {
        ptest_fail("expected the Linux peer's interface with carrier and no configuration");
        goto done;
    }
    config.id = nic.id;
    if (Fcntl(control, (long)&config, PTOS_IP_IF_SET) != 0) {
        ptest_fail("unable to configure the Linux peer's interface");
        goto done;
    }
    for (i = 0; i < 40; i++) {
        if (Fcntl(control, (long)&nic, PTOS_IP_IF_GET) == 0 &&
            (nic.flags & PTOS_IP_IF_IPV6_READY))
            break;
        Fpoll_time64(NULL, 0, 100);
    }
    if (i == 40) {
        ptest_fail("IPv6 duplicate address detection did not finish");
    } else {
        ptest_pass();
        for (i = 0; i < 4; i++) {
            IP_ADDRESS *peer = i < 2 ? &peer4 : &peer6;
            socklen_t size = i < 2 ? sizeof(peer->v4) : sizeof(peer->v6);

            memcpy(i < 2 ? peer->v4.port : peer->v6.port, ports + 2 * i, 2);
            qualify_peer(names[i], peer, size, i & 1 ? SOCK_DGRAM : SOCK_STREAM);
        }
    }

    ptest_begin("external IP peer cleanup");
    config = (PTOS_IP_IF_CONFIG){.version = PTOS_IP_IF_VERSION, .size = sizeof(config), .id = nic.id};
    CHECK(Fcntl(control, (long)&config, PTOS_IP_IF_SET) == 0);
    ptest_pass();
done:
    if (control >= 0)
        close(control);
}
