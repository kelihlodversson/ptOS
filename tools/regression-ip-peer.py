#!/usr/bin/env python3
"""Loopback-only Linux socket peer for QEMU's native IP regression suite."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from pathlib import Path
import socket
import struct
import time

TCP_BYTES = 8192
UDP_LENGTHS = (19, 1103)


def pattern(length):
    return bytes((i * 29 + i // 251) & 255 for i in range(length))


def reply(data):
    return bytes(byte ^ 128 for byte in data)


def arm_timeout(sock, deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("peer deadline expired")
    sock.settimeout(remaining)


def exchange_tcp(listener, deadline):
    arm_timeout(listener, deadline)
    stream, _ = listener.accept()
    with stream:
        data = bytearray()
        while len(data) < TCP_BYTES:
            arm_timeout(stream, deadline)
            block = stream.recv(TCP_BYTES - len(data))
            if not block:
                raise ValueError("TCP peer closed before sending the complete stream")
            data.extend(block)
        if data != pattern(TCP_BYTES):
            raise ValueError("TCP request has incorrect contents")
        arm_timeout(stream, deadline)
        if stream.recv(1):
            raise ValueError("TCP request contains trailing data")
        arm_timeout(stream, deadline)
        stream.sendall(reply(data))
        stream.shutdown(socket.SHUT_WR)


def exchange_udp(server, deadline):
    first_source = None
    for length in UDP_LENGTHS:
        arm_timeout(server, deadline)
        data, source = server.recvfrom(length + 1)
        if data != pattern(length):
            raise ValueError("UDP datagram has incorrect length or contents")
        if first_source is None:
            first_source = source
        elif source != first_source:
            raise ValueError("UDP sender changed between datagrams")
        arm_timeout(server, deadline)
        if server.sendto(reply(data), source) != length:
            raise ValueError("UDP reply was sent only in part")


def exchange(name, operation, sock, deadline, clients):
    try:
        for _ in range(clients):
            operation(sock, deadline)
    except (OSError, ValueError) as exc:
        raise RuntimeError(f"{name}: {exc}") from exc
    print(f"Linux peer {name}: PASS", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ports", type=Path, help="guest-visible file containing four big-endian ports")
    parser.add_argument("timeout", type=int, help="peer lifetime in seconds")
    parser.add_argument("--clients", type=int, choices=(1, 2), default=1,
                        help="one static client plus an optional shared libc client")
    args = parser.parse_args()

    endpoints = []
    ports = []
    with ExitStack() as stack:
        for address, family, version in (("127.0.0.1", socket.AF_INET, "IPv4"),
                                         ("::1", socket.AF_INET6, "IPv6")):
            for protocol, kind, operation in (("TCP", socket.SOCK_STREAM, exchange_tcp),
                                              ("UDP", socket.SOCK_DGRAM, exchange_udp)):
                sock = stack.enter_context(socket.socket(family, kind))
                if family == socket.AF_INET6:
                    sock.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
                sock.bind((address, 0))
                if kind == socket.SOCK_STREAM:
                    sock.listen(1)
                ports.append(sock.getsockname()[1])
                endpoints.append((f"{version} {protocol}", operation, sock))

        temporary = args.ports.with_suffix(".TMP")
        temporary.write_bytes(struct.pack("!4H", *ports))
        temporary.replace(args.ports)
        deadline = time.monotonic() + args.timeout
        with ThreadPoolExecutor(max_workers=len(endpoints)) as workers:
            futures = [workers.submit(exchange, *endpoint, deadline, args.clients) for endpoint in endpoints]
            for future in futures:
                future.result()


if __name__ == "__main__":
    main()
