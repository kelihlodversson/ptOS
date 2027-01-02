/* BSD socket exchanges with the Linux QEMU host peer. GPL version 2 or later. */
#include <arpa/inet.h>
#include <errno.h>
#include <mint/mintbind.h>
#include <mint/osbind.h>
#include <mint/poll.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#ifndef TEST_SHARED_IP_PEER
#include "test.h"
#include "../../include/ip_interface_abi.h"
#endif

#define TCP_BYTES 8192
#define IO_TIMEOUT_MS 5000
typedef union {
    struct sockaddr sa;
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
} IP_ADDRESS;

static int ready(long fd, uint16_t events)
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
    unsigned char control[CMSG_SPACE(sizeof(__ptos_fd_t))];
    struct iovec vectors[] = {{data, 1}, {data + 1, sizeof(data) - 1}};
    struct msghdr reply = {
        .msg_iov = vectors, .msg_iovlen = 2,
        .msg_control = control, .msg_controllen = sizeof(control),
    };
    unsigned i;

    for (i = 0; i < size; i++)
        data[i] = sample(i);
    if (send(fd, data, size, MSG_DONTWAIT) != (long)size || !ready(fd, POLLIN))
        return 0;
    memset(control, 0xaa, sizeof(control));
    if (recvmsg(fd, &reply, MSG_DONTWAIT) != (long)size || reply.msg_controllen || reply.msg_flags)
        return 0;
    for (i = 0; i < sizeof(control); i++)
        if (control[i] != 0xaa)
            return 0;
    for (i = 0; i < size; i++)
        if (data[i] != (sample(i) ^ 128))
            return 0;
    return 1;
}

static int exchange_peer(unsigned index, const unsigned char port[2])
{
    IP_ADDRESS peer = {0};
    socklen_t size;
    uint16_t number = ((uint16_t)port[0] << 8) | port[1];
    int type = index & 1 ? SOCK_DGRAM : SOCK_STREAM;
    long fd, result;
    int32_t error = -1;
    socklen_t error_size = sizeof(error);
    int passed = 0;

    if (index < 2) {
        peer.v4.sin_family = AF_INET;
        peer.v4.sin_port = htons(number);
        size = sizeof(peer.v4);
        if (inet_pton(AF_INET, "198.51.100.2", &peer.v4.sin_addr) != 1)
            return 0;
    } else {
        peer.v6.sin6_family = AF_INET6;
        peer.v6.sin6_port = htons(number);
        size = sizeof(peer.v6);
        if (inet_pton(AF_INET6, "2001:db8:1::2", &peer.v6.sin6_addr) != 1)
            return 0;
    }
    fd = socket(peer.sa.sa_family, type, 0);
    if (fd < 0)
        return 0;
    if (Fcntl(fd, O_NONBLOCK, F_SETFL) != 0)
        goto done;
    result = connect(fd, &peer.sa, size);
    if (result != 0 && (type != SOCK_STREAM || errno != EINPROGRESS ||
        !ready(fd, POLLOUT) ||
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_size) != 0 || error))
        goto done;

    if (type == SOCK_STREAM)
        passed = send_stream(fd) && receive_stream(fd);
    else
        passed = exchange_datagram(fd, 19) && exchange_datagram(fd, 1103);
done:
    close(fd);
    return passed;
}

static long load_ports(unsigned char ports[9])
{
    long file = Fopen("C:\\IPPEER.DAT", 0);
    long count;

    if (file < 0)
        return file;
    count = Fread(file, 9, ports);
    Fclose(file);
    return count;
}

#ifdef TEST_SHARED_IP_PEER
int main(void)
{
    unsigned char ports[9];
    unsigned i;

    if (load_ports(ports) != 8)
        return 1;
    for (i = 0; i < 4; i++)
        if (!exchange_peer(i, ports + 2 * i))
            return i + 2;
    return 0;
}
#else
void test_native_ip_peer(void);

static int find_peer_interface(long fd, PTOS_IP_IF_CONFIG *nic, unsigned unit)
{
    const unsigned char peer_mac[] = {0x52, 0x54, 0, 0x12, 0x24, unit};

    /* MMIO and PCI can enumerate the two QEMU devices in different orders. */
    while (Fcntl(fd, (long)nic, PTOS_IP_IF_NEXT) == 0) {
        PTOS_MINT_IFREQ request = {0};
        char name[IF_NAMESIZE];

        if (strcmp(nic->name, "vnet"))
            continue;
        if (!if_indextoname(nic->id, name) || if_nametoindex(name) != nic->id ||
            strlen(name) >= sizeof(request.name))
            return 0;
        strcpy(request.name, name);
        if (Fcntl(fd, (long)&request, GEMDOS_SIOCGIFHWADDR) == 0 &&
            request.value.link.family == PTOS_MINT_AF_LINK &&
            request.value.link.length == sizeof(peer_mac) &&
            !memcmp(request.value.link.address, peer_mac, sizeof(peer_mac)))
            return 1;
    }
    return 0;
}

static long run_netcfg(char **argv)
{
    char *envp[] = {"PTOSTEST=1", NULL};

    return Pexecve(0, argv[0], argv, envp);
}

static int dhcp_fixture_state(long fd, PTOS_IP_IF_CONFIG *nic, const UBYTE address[4],
                              const UBYTE gateway[4], const UBYTE ipv6[16], unsigned default_flag)
{
    static const UBYTE zero[4], mask[] = {255, 255, 255, 0};

    return Fcntl(fd, (long)nic, PTOS_IP_IF_GET) == 0 &&
           (nic->flags & (PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT)) == (PTOS_IP_IF_UP | default_flag) &&
           !memcmp(nic->ipv4, address, 4) && !memcmp(nic->mask, address[0] ? mask : zero, 4) &&
           !memcmp(nic->gateway, gateway, 4) && !memcmp(nic->ipv6, ipv6, 16);
}

static int dhcp4_port_scope(void)
{
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons(PTOS_DHCP4_CLIENT_PORT)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons(PTOS_DHCP4_CLIENT_PORT)};
    long fd4 = socket(AF_INET, SOCK_DGRAM, 0), fd6 = socket(AF_INET6, SOCK_DGRAM, 0);
    int ok = fd4 >= 0 && fd6 >= 0 && bind(fd4, (struct sockaddr *)&v4, sizeof(v4)) < 0 && errno == EACCES &&
             bind(fd6, (struct sockaddr *)&v6, sizeof(v6)) < 0 && errno == EACCES &&
             inet_pton(AF_INET6, "::1", &v6.sin6_addr) == 1 && bind(fd6, (struct sockaddr *)&v6, sizeof(v6)) == 0;

    if (fd4 >= 0)
        close(fd4);
    if (fd6 >= 0)
        close(fd6);
    return ok;
}

#ifdef TEST_WITH_SIGNALS
static int dhcp4_signal_stop(long fd, PTOS_IP_IF_CONFIG *nic, const UBYTE ip[4], const UBYTE router[4],
                             const UBYTE ipv6[16], char **args, char **envp)
{
    static const UBYTE zero[4];
    sigset_t blocked, previous;
    unsigned attempt;
    long pid, result = 0;
    int signaled = 0;

    sigemptyset(&blocked);
    sigaddset(&blocked, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &blocked, &previous))
        return 0;
    pid = Pexecve(100, args[0], args, envp);
    sigprocmask(SIG_SETMASK, &previous, NULL);
    if (pid <= 0)
        return 0;
    for (attempt = 0; attempt < 160; attempt++) {
        if (!signaled && dhcp_fixture_state(fd, nic, ip, router, ipv6, PTOS_IP_IF_DEFAULT))
            signaled = Pkill((short)pid, SIGTERM) == 0;
        result = Pwaitpid((short)pid, 1, 0);
        if (result)
            break;
        Fpoll_time64(NULL, 0, 50);
    }
    if (!result) {
        Pkill((short)pid, SIGKILL);
        Pwaitpid((short)pid, 0, 0);
    }
    return signaled && result == (pid << 16) && dhcp_fixture_state(fd, nic, zero, zero, ipv6, 0);
}
#endif

static const char *check_dhcp4(long fd)
{
    static const UBYTE static_ip[] = {192, 0, 2, 99}, leased_ip[] = {192, 0, 2, 15};
    static const UBYTE gateway[] = {192, 0, 2, 2}, mask[] = {255, 255, 255, 0}, zero[4];
    static const UBYTE ipv6[16] = {0x20, 1, 0x0d, 0xb8, 0, 2, [15] = 99};
    PTOS_IP_IF_CONFIG nic = {.version = PTOS_IP_IF_VERSION, .size = sizeof(nic)}, other = nic;
    char name[IF_NAMESIZE], path[] = "C:\\netcfg";
    char *args[] = {path, "dhcp", name, NULL};
    char *envp[] = {"PTOSTEST=1", NULL};
    long pid, result = 0;
    unsigned attempt;
    int observed_initial = 0, observed_router = 0, expired, stopped = 1;

    if (!dhcp4_port_scope())
        return "reserve DHCPv4 port 68 while allowing an IPv6-only address";
    if (!find_peer_interface(fd, &nic, 1) || !if_indextoname(nic.id, name) ||
        nic.flags != PTOS_IP_IF_CARRIER)
        return "expected an unused DHCPv4 fixture interface with carrier";
    nic.flags = PTOS_IP_IF_UP;
    memcpy(nic.ipv4, static_ip, sizeof(static_ip));
    memcpy(nic.mask, mask, sizeof(mask));
    memcpy(nic.ipv6, ipv6, sizeof(ipv6));
    if (Fcntl(fd, (long)&nic, PTOS_IP_IF_SET))
        return "could not prepare static addresses";
    if (Pseteuid(1000) != 1000) {
        Pseteuid(0);
        return "could not switch to an ordinary user";
    }
    result = run_netcfg(args);
    if (Pseteuid(0) || result != 1 || !dhcp_fixture_state(fd, &nic, static_ip, zero, ipv6, 0) ||
        run_netcfg(args) != 1 || !dhcp_fixture_state(fd, &nic, static_ip, zero, ipv6, 0))
        return "permission denial and server NAK must preserve the static configuration";
    nic.flags = 0;
    memset(nic.ipv4, 0, sizeof(nic.ipv4));
    memset(nic.mask, 0, sizeof(nic.mask));
    if (Fcntl(fd, (long)&nic, PTOS_IP_IF_SET))
        return "could not set up an interface without an IPv4 address";
    if (!find_peer_interface(fd, &other, 2) || other.flags != PTOS_IP_IF_CARRIER)
        return "expected a separate unused interface for the DHCP address collision";
    other.flags = PTOS_IP_IF_UP;
    memcpy(other.ipv4, gateway, sizeof(gateway));
    memcpy(other.mask, mask, sizeof(mask));
    if (Fcntl(fd, (long)&other, PTOS_IP_IF_SET))
        return "could not assign the DHCP server's IPv4 address on the separate link";
    pid = Pexecve(100, path, args, envp);
    if (pid <= 0) {
        other.flags = 0;
        memset(other.ipv4, 0, sizeof(other.ipv4));
        memset(other.mask, 0, sizeof(other.mask));
        Fcntl(fd, (long)&other, PTOS_IP_IF_SET);
        return "could not start the foreground DHCPv4 client";
    }
    for (attempt = 0; attempt < 400; attempt++) {
        observed_initial |= dhcp_fixture_state(fd, &nic, leased_ip, zero, ipv6, 0);
        observed_router |= dhcp_fixture_state(fd, &nic, leased_ip, gateway, ipv6, PTOS_IP_IF_DEFAULT);
        result = Pwaitpid((short)pid, 1, 0);
        if (result)
            break;
        Fpoll_time64(NULL, 0, 50);
    }
    if (!result) {
        Pkill((short)pid, SIGKILL);
        Pwaitpid((short)pid, 0, 0);
    }
    expired = dhcp_fixture_state(fd, &nic, zero, zero, ipv6, 0);
#ifdef TEST_WITH_SIGNALS
    if (observed_initial && observed_router && expired)
        stopped = dhcp4_signal_stop(fd, &nic, leased_ip, gateway, ipv6, args, envp);
#endif
    nic.flags = 0;
    memset(nic.ipv4, 0, sizeof(nic.ipv4));
    memset(nic.mask, 0, sizeof(nic.mask));
    memset(nic.gateway, 0, sizeof(nic.gateway));
    memset(nic.ipv6, 0, sizeof(nic.ipv6));
    other.flags = 0;
    memset(other.ipv4, 0, sizeof(other.ipv4));
    memset(other.mask, 0, sizeof(other.mask));
    if (Fcntl(fd, (long)&other, PTOS_IP_IF_SET) || Fcntl(fd, (long)&nic, PTOS_IP_IF_SET))
        return "could not restore the DHCPv4 fixture interfaces";
    if (!observed_initial || !observed_router || result != ((pid << 16) | 1) || !expired)
        return "apply a short IPv4 lease, install a router on renewal and withdraw it on expiry";
    if (!stopped)
        return "withdraw an active lease and preserve IPv6 after SIGTERM";
    return NULL;
}

static int check_netcfg_output_failure(char **argv)
{
    const long stdout_fd = 1;
    long saved = Fdup(stdout_fd), read_only = Fopen("C:\\IPPEER.DAT", FO_READ);
    long status = -1;

    if (saved >= 0 && read_only >= 0 && Fforce(stdout_fd, read_only) == 0) {
        status = run_netcfg(argv);
        if (Fforce(stdout_fd, saved) != 0)
            status = -1;
    }
    if (read_only >= 0)
        Fclose(read_only);
    if (saved >= 0)
        Fclose(saved);
    return status == 1;
}

static const char *configure_peer_with_netcfg(long fd, PTOS_IP_IF_CONFIG *nic, char name[IF_NAMESIZE])
{
    char path[] = "C:\\netcfg";
    char *list[] = {path, NULL};
    char *show[] = {path, "show", name, NULL};
    char *up[] = {path, "set", name, "up", NULL};
    char *invalid[] = {path, "set", name, "up", "inet", "198.51.100.15/24",
                       "inet6", "2001:db8:1::f/63", NULL};
    char *set[] = {path, "set", name, "up", "default", "inet", "198.51.100.15/24",
                   "gateway", "198.51.100.2", "inet6", "2001:db8:1::f/64", NULL};
    static const UBYTE ipv4[] = {198, 51, 100, 15}, mask[] = {255, 255, 255, 0};
    static const UBYTE gateway[] = {198, 51, 100, 2};
    static const UBYTE ipv6[16] = {0x20, 1, 0x0d, 0xb8, [5] = 1, [15] = 15};
    PTOS_IP_IF_CONFIG original = *nic;
    long read_status, write_status;

    if (!if_indextoname(nic->id, name) || run_netcfg(list) != 0)
        return "netcfg could not list the interfaces";
    if (!check_netcfg_output_failure(show))
        return "netcfg did not report a failure writing interface status";
    if (run_netcfg(invalid) != 1)
        return "netcfg accepted an unsupported IPv6 prefix";
    if (Fcntl(fd, (long)nic, PTOS_IP_IF_GET) != 0 || memcmp(nic, &original, sizeof(*nic)))
        return "netcfg applied part of an invalid configuration";

    if (Pseteuid(123) != 123)
        return "unable to drop effective UID before running netcfg";
    read_status = run_netcfg(show);
    write_status = run_netcfg(up);
    if (Pseteuid(0) != 0)
        return "unable to restore effective UID after running netcfg";
    if (read_status != 0 || write_status != 1)
        return "netcfg did not allow inspection and deny writes as an ordinary user";
    if (Fcntl(fd, (long)nic, PTOS_IP_IF_GET) != 0 || memcmp(nic, &original, sizeof(*nic)))
        return "netcfg changed the interface without permission";

    if (run_netcfg(set) != 0 || Fcntl(fd, (long)nic, PTOS_IP_IF_GET) != 0)
        return "netcfg could not configure both address families";
    if ((nic->flags & (PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT | PTOS_IP_IF_CARRIER)) !=
        (PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT | PTOS_IP_IF_CARRIER) ||
        memcmp(nic->ipv4, ipv4, sizeof(ipv4)) || memcmp(nic->mask, mask, sizeof(mask)) ||
        memcmp(nic->gateway, gateway, sizeof(gateway)) || memcmp(nic->ipv6, ipv6, sizeof(ipv6)))
        return "netcfg did not install the requested addresses and default route";
    return NULL;
}

void test_native_ip_peer(void)
{
    static const char *const names[] = {
        "external IPv4 TCP", "external IPv4 UDP", "external IPv6 TCP", "external IPv6 UDP",
    };
    PTOS_IP_IF_CONFIG nic = {.version = PTOS_IP_IF_VERSION, .size = sizeof(nic)};
    PTOS_IP_IF_STATS_REQUEST stats = {.version = PTOS_IP_IF_VERSION, .size = sizeof(stats)};
    PTOS_IF_COUNTERS before;
    char name[IF_NAMESIZE] = {0};
    char path[] = "C:\\netcfg";
    char *show[] = {path, "show", name, NULL};
    char *clear[] = {path, "set", name, "down", "inet", "none", "inet6", "none", NULL};
    const char *failure;
    unsigned char ports[9];
    long count = load_ports(ports), result;
    unsigned i;
    long control = -1;

    /* Secondary boots have no Linux peer. The runner requires this suite's
     * four receipts for the primary production IP boot. */
    if (count == -ENOENT)
        return;
    ptest_begin("external IP peer setup");
    if (count < 0) {
        ptest_fail("unable to open the Linux peer port file");
        return;
    }
    if (count != 8) {
        ptest_fail("invalid Linux peer port file");
        return;
    }

    control = socket(AF_INET, SOCK_DGRAM, 0);
    if (control < 0 || !find_peer_interface(control, &nic, 2) || nic.flags != PTOS_IP_IF_CARRIER) {
        ptest_fail("expected the Linux peer's interface with carrier and no configuration");
        goto done;
    }
    ptest_pass();
    stats.id = nic.id;
    failure = configure_peer_with_netcfg(control, &nic, name);
    ptest_begin("external netcfg interface configuration");
    if (failure) {
        ptest_fail(failure);
        goto cleanup;
    }
    ptest_pass();
    ptest_begin("external IP peer readiness");
    for (i = 0; i < 40; i++) {
        if (Fcntl(control, (long)&nic, PTOS_IP_IF_GET) == 0 &&
            (nic.flags & PTOS_IP_IF_IPV6_READY))
            break;
        Fpoll_time64(NULL, 0, 100);
    }
    if (i == 40) {
        ptest_fail("IPv6 duplicate address detection did not finish");
    } else if (Fcntl(control, (long)&stats, PTOS_IP_IF_STATS) != 0) {
        ptest_fail("unable to read the Linux peer interface counters");
    } else {
        before = stats.counters;
        ptest_pass();
        for (i = 0; i < 4; i++) {
            ptest_begin(names[i]);
            ptest_assert_msg(exchange_peer(i, ports + 2 * i), "BSD socket exchange failed");
            ptest_pass();
        }
#ifdef TEST_WITH_ELF_SHARED
        static const char shared_path[] = "C:\\IPPEER.ELF";
        char *argv[] = {(char *)shared_path, NULL};
        char *envp[] = {"PTOSTEST=1", NULL};
        long shared;

        ptest_begin("external shared libc IPv4 and IPv6");
        shared = Pexecve(0, shared_path, argv, envp);
        if (shared) {
            char status[72];

            snprintf(status, sizeof(status), "shared client exit %ld (%s)", shared,
                     shared >= 2 && shared <= 5 ? names[shared - 2] : "startup or setup");
            ptest_fail(status);
        } else {
            ptest_pass();
        }
#endif
        result = run_netcfg(show);
        ptest_begin("external XIF traffic counters");
        ptest_assert_msg(result == 0 && Fcntl(control, (long)&stats, PTOS_IP_IF_STATS) == 0 &&
                         stats.counters.in_packets != before.in_packets &&
                         stats.counters.out_packets != before.out_packets,
                         "peer traffic must update both interface directions");
        ptest_pass();
    }

cleanup:
    result = name[0] ? run_netcfg(clear) : -1;
    ptest_begin("external netcfg interface cleanup");
    ptest_assert_msg(result == 0 && Fcntl(control, (long)&nic, PTOS_IP_IF_GET) == 0 &&
                     !(nic.flags & (PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT)) &&
                     !memcmp(nic.ipv4, (const UBYTE[4]){0}, sizeof(nic.ipv4)) &&
                     !memcmp(nic.gateway, (const UBYTE[4]){0}, sizeof(nic.gateway)) &&
                     !memcmp(nic.ipv6, (const UBYTE[16]){0}, sizeof(nic.ipv6)),
                     "netcfg did not clear the interface configuration");
    ptest_pass();
    failure = check_dhcp4(control);
    ptest_begin("external netcfg DHCPv4 lifecycle");
    if (failure)
        ptest_fail(failure);
    else
        ptest_pass();
done:
    if (control >= 0)
        close(control);
}
#endif
