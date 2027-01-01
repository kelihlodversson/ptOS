/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <arpa/inet.h>
#include <errno.h>
#include <mint/mintbind.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../include/ip_interface_abi.h"
#include "dhcp4.h"

static const char usage[] =
    "Usage: netcfg [show [INTERFACE]]\n"
    "       netcfg set INTERFACE [up|down] [default|nodefault]\n"
    "           [inet ADDRESS/PREFIX|none] [gateway ADDRESS|none]\n"
    "           [inet6 ADDRESS/64|none]\n"
    "       netcfg dhcp INTERFACE\n";

static int report_error(const char *operation, int error)
{
    fprintf(stderr, "netcfg: %s: %s (%d)\n", operation, strerror(error), error);
    return EXIT_FAILURE;
}

static int finish_output(void)
{
    if (fflush(stdout) == EOF || ferror(stdout))
        return report_error("write output", errno ? errno : EIO);
    return EXIT_SUCCESS;
}

static int parse_cidr(int family, const char *input, UBYTE *address, unsigned *prefix)
{
    char host[INET6_ADDRSTRLEN];
    const char *slash = strchr(input, '/'), *digit;
    unsigned length, bits = 0, maximum = family == AF_INET ? 32 : 64;

    if (!slash || slash == input || (size_t)(slash - input) >= sizeof(host) || !slash[1])
        return 0;
    length = slash - input;
    memcpy(host, input, length);
    host[length] = 0;
    for (digit = slash + 1; *digit; digit++) {
        if (*digit < '0' || *digit > '9')
            return 0;
        bits = bits * 10 + (*digit - '0');
        if (bits > maximum)
            return 0;
    }
    if (!bits || (family == AF_INET6 && bits != 64) || inet_pton(family, host, address) != 1)
        return 0;
    if (!memcmp(address, (const UBYTE[16]){0}, family == AF_INET ? 4 : 16))
        return 0;
    *prefix = bits;
    return 1;
}

static int set_address_option(PTOS_IP_IF_CONFIG *config, const char *option, const char *value)
{
    unsigned prefix, byte;
    uint32_t mask;
    int clear = !strcmp(value, "none");

    if (!strcmp(option, "inet")) {
        if (clear) {
            memset(config->ipv4, 0, sizeof(config->ipv4));
            memset(config->mask, 0, sizeof(config->mask));
            memset(config->gateway, 0, sizeof(config->gateway));
        } else {
            if (!parse_cidr(AF_INET, value, config->ipv4, &prefix))
                return 0;
            mask = UINT32_MAX << (32 - prefix);
            for (byte = 0; byte < sizeof(config->mask); byte++)
                config->mask[byte] = mask >> (24 - 8 * byte);
        }
    } else if (!strcmp(option, "inet6")) {
        if (clear)
            memset(config->ipv6, 0, sizeof(config->ipv6));
        else if (!parse_cidr(AF_INET6, value, config->ipv6, &prefix))
            return 0;
    } else if (!strcmp(option, "gateway")) {
        if (clear)
            memset(config->gateway, 0, sizeof(config->gateway));
        else if (inet_pton(AF_INET, value, config->gateway) != 1)
            return 0;
    } else {
        return 0;
    }
    return 1;
}

static int configure(long fd, PTOS_IP_IF_CONFIG *config, int argc, char **argv)
{
    const char *option;
    long result;
    int i;

    config->flags &= PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT;
    for (i = 0; i < argc; i++) {
        option = argv[i];
        if (!strcmp(option, "up"))
            config->flags |= PTOS_IP_IF_UP;
        else if (!strcmp(option, "down"))
            config->flags &= ~(PTOS_IP_IF_UP | PTOS_IP_IF_DEFAULT);
        else if (!strcmp(option, "default"))
            config->flags |= PTOS_IP_IF_DEFAULT;
        else if (!strcmp(option, "nodefault"))
            config->flags &= ~PTOS_IP_IF_DEFAULT;
        else if (i + 1 == argc || !set_address_option(config, option, argv[++i])) {
            fprintf(stderr, "netcfg: invalid or incomplete option: %s\n", option);
            fputs(usage, stderr);
            return EXIT_FAILURE;
        }
    }
    result = Fcntl(fd, (long)config, PTOS_IP_IF_SET);
    return result < 0 ? report_error("configure interface", -result) : EXIT_SUCCESS;
}

static unsigned ipv4_prefix(const UBYTE mask[4])
{
    uint32_t bits = ((uint32_t)mask[0] << 24) | ((uint32_t)mask[1] << 16) |
                    ((uint32_t)mask[2] << 8) | mask[3];
    unsigned prefix = 0;

    while (bits & UINT32_C(0x80000000)) {
        bits <<= 1;
        prefix++;
    }
    return prefix;
}

static int show(long fd, const PTOS_IP_IF_CONFIG *config)
{
    static const UBYTE zero[16] = {0};
    PTOS_IP_IF_STATS_REQUEST stats = {
        .version = PTOS_IP_IF_VERSION, .size = sizeof(stats), .id = config->id,
    };
    char name[IF_NAMESIZE], address[INET6_ADDRSTRLEN];
    long result;

    if (!if_indextoname(config->id, name))
        return report_error("read interface name", errno);
    result = Fcntl(fd, (long)&stats, PTOS_IP_IF_STATS);
    if (result < 0)
        return report_error("read interface counters", -result);

    printf("%s: index %lu mtu %u %s carrier %s%s\n", name, (unsigned long)config->id,
           (unsigned)config->mtu, (config->flags & PTOS_IP_IF_UP) ? "up" : "down",
           (config->flags & PTOS_IP_IF_CARRIER) ? "up" : "down",
           (config->flags & PTOS_IP_IF_DEFAULT) ? " default" : "");
    if (memcmp(config->ipv4, zero, sizeof(config->ipv4))) {
        inet_ntop(AF_INET, config->ipv4, address, sizeof(address));
        printf("  inet %s/%u\n", address, ipv4_prefix(config->mask));
    }
    if (memcmp(config->gateway, zero, sizeof(config->gateway))) {
        inet_ntop(AF_INET, config->gateway, address, sizeof(address));
        printf("  gateway %s\n", address);
    }
    if (memcmp(config->ipv6, zero, sizeof(config->ipv6))) {
        inet_ntop(AF_INET6, config->ipv6, address, sizeof(address));
        printf("  inet6 %s/64 %s\n", address,
               (config->flags & PTOS_IP_IF_IPV6_READY) ? "ready" : "not ready");
    }
    if (memcmp(config->link_local, zero, sizeof(config->link_local))) {
        inet_ntop(AF_INET6, config->link_local, address, sizeof(address));
        printf("  link-local %s%%%lu\n", address, (unsigned long)config->id);
    }
    printf("  rx packets %lu errors %lu  tx packets %lu errors %lu  collisions %lu\n",
           (unsigned long)stats.counters.in_packets, (unsigned long)stats.counters.in_errors,
           (unsigned long)stats.counters.out_packets, (unsigned long)stats.counters.out_errors,
           (unsigned long)stats.counters.collisions);
    return EXIT_SUCCESS;
}

static int show_all(long fd, PTOS_IP_IF_CONFIG *config)
{
    ULONG previous;
    long result;

    for (;;) {
        previous = config->id;
        result = Fcntl(fd, (long)config, PTOS_IP_IF_NEXT);
        if (result == -ENODEV) {
            if (!previous)
                puts("No network interfaces");
            return EXIT_SUCCESS;
        }
        if (result < 0)
            return report_error("list interfaces", -result);
        if (config->id <= previous)
            return report_error("list interfaces", EIO);
        if (show(fd, config) != EXIT_SUCCESS)
            return EXIT_FAILURE;
    }
}

int main(int argc, char **argv)
{
    PTOS_IP_IF_CONFIG config = {.version = PTOS_IP_IF_VERSION, .size = sizeof(config)};
    int set = argc >= 4 && !strcmp(argv[1], "set");
    int dhcp = argc == 3 && !strcmp(argv[1], "dhcp");
    long fd, result;
    int status;

    if (argc == 2 && !strcmp(argv[1], "--help")) {
        fputs(usage, stdout);
        return finish_output();
    }
    if (argc > 1 && !set && !dhcp && (strcmp(argv[1], "show") || argc > 3)) {
        fputs(usage, stderr);
        return EXIT_FAILURE;
    }
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        if (errno == EAGAIN)
            return report_error("IP is not ready (check the trusted entropy provider)", errno);
        return report_error("open IP control socket", errno);
    }

    if (argc < 3) {
        status = show_all(fd, &config);
    } else {
        config.id = if_nametoindex(argv[2]);
        if (!config.id) {
            status = report_error(argv[2], errno);
        } else {
            result = Fcntl(fd, (long)&config, PTOS_IP_IF_GET);
            if (result < 0)
                status = report_error(argv[2], -result);
            else if (set)
                status = configure(fd, &config, argc - 3, argv + 3);
            else if (dhcp)
                status = netcfg_dhcp4(fd, &config, argv[2]);
            else
                status = show(fd, &config);
        }
    }
    if (status == EXIT_SUCCESS)
        status = finish_output();
    close(fd);
    return status;
}
