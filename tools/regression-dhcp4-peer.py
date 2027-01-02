#!/usr/bin/env python3
"""A deterministic DHCPv4 server on a QEMU Ethernet hub over loopback TCP."""

import argparse
import ipaddress
from pathlib import Path
import socket
import struct
import time

CLIENT = bytes.fromhex("525400122401")
SERVER = bytes.fromhex("5254001224a1")
BROADCAST = b"\xff" * 6
ZERO = b"\0" * 4
BCAST_IP = b"\xff" * 4
SERVER_IP = ipaddress.IPv4Address("192.0.2.2").packed
LEASE_IP = ipaddress.IPv4Address("192.0.2.15").packed
COOKIE = bytes((99, 130, 83, 99))
LEASE = 7
SHORT_LEASE = 3


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_exact(conn, length):
    data = b""
    while len(data) < length:
        chunk = conn.recv(length - len(data))
        if not chunk:
            raise EOFError("QEMU closed its Ethernet link")
        data += chunk
    return data


def send_frame(conn, destination, protocol, payload):
    frame = (destination + SERVER + struct.pack("!H", protocol) + payload).ljust(60, b"\0")
    conn.sendall(struct.pack("!I", len(frame)) + frame)


def checksum(data):
    words = struct.unpack(f"!{len(data) // 2}H", data)
    total = sum(words)
    total = (total & 0xFFFF) + (total >> 16)
    return (~(total + (total >> 16))) & 0xFFFF


def send_dhcp(conn, request, kind, unicast=False, lifetime=LEASE, router=False):
    yiaddr = ZERO if kind == 6 else LEASE_IP
    packet = bytearray(240)
    packet[:4] = bytes((2, 1, 6, 0))
    packet[4:8] = request[4:8]
    packet[16:20] = yiaddr
    packet[28:34] = CLIENT
    packet[236:240] = COOKIE
    packet += bytes((53, 1, kind, 54, 4)) + SERVER_IP
    if kind == 5:
        route = bytes((1, 4, 255, 255, 255, 0))
        if router:
            route += bytes((3, 4)) + SERVER_IP
        route += b"\xff"
        packet[108:108 + len(route)] = route
        packet += bytes((52, 1, 1))
    if kind != 6:
        timers = (lifetime, 1, 2) if lifetime == SHORT_LEASE else (lifetime, 2, 5)
        for key, value in zip((51, 58, 59), timers):
            packet += bytes((key, 4)) + struct.pack("!I", value)
    packet += b"\xff"
    udp = struct.pack("!HHHH", 67, 68, 8 + len(packet), 0) + packet
    destination = LEASE_IP if unicast else BCAST_IP
    header = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), 0, 0, 64, 17, 0, SERVER_IP, destination)
    header = header[:10] + struct.pack("!H", checksum(header)) + header[12:]
    send_frame(conn, CLIENT if unicast else BROADCAST, 0x0800, header + udp)


def options(packet):
    offset = 240
    result = {}
    while offset < len(packet):
        kind = packet[offset]
        offset += 1
        if kind == 255:
            return result
        if kind == 0:
            continue
        size = packet[offset]
        offset += 1
        require(offset + size <= len(packet), "invalid DHCP option size")
        result[kind] = packet[offset:offset + size]
        offset += size
    raise ValueError("DHCP message has no option end")


def receive_request(conn, deadline):
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("DHCP fixture deadline expired")
        conn.settimeout(remaining)
        size = struct.unpack("!I", read_exact(conn, 4))[0]
        require(14 <= size <= 2048, "invalid QEMU Ethernet frame length")
        frame = read_exact(conn, size)
        if frame[6:12] != CLIENT:
            continue
        if frame[12:14] == b"\x08\x06":
            if frame[20:22] == b"\0\x01" and frame[38:42] == SERVER_IP:
                arp = struct.pack("!HHBBH", 1, 0x0800, 6, 4, 2) + SERVER + SERVER_IP + CLIENT + frame[28:32]
                send_frame(conn, CLIENT, 0x0806, arp)
            continue
        if len(frame) < 14 + 20 + 8 + 240 or frame[12:14] != b"\x08\x00" or frame[23] != 17:
            continue
        udp = 14 + (frame[14] & 15) * 4
        if frame[udp:udp + 4] != struct.pack("!HH", 68, 67):
            continue
        length = struct.unpack_from("!H", frame, udp + 4)[0]
        packet = frame[udp + 8:udp + length]
        require(packet[:3] == b"\x01\x01\x06" and packet[28:34] == CLIENT and packet[236:240] == COOKIE,
                "invalid DHCP client header")
        return frame[26:30], frame[30:34], packet, options(packet)


def serve_stop(conn, deadline, pending_discover):
    offered = None
    if pending_discover is not None:
        offered = pending_discover[4:8]
        send_dhcp(conn, pending_discover, 2)
    while True:
        source, destination, packet, opts = receive_request(conn, deadline)
        kind = opts.get(53)
        if kind == b"\x01":
            offered = packet[4:8]
            send_dhcp(conn, packet, 2)
        elif kind == b"\x03" and opts.get(54) == SERVER_IP:
            require(source == ZERO and destination == BCAST_IP and packet[4:8] == offered,
                    "invalid DHCP selection for the signal test")
            send_dhcp(conn, packet, 5, unicast=True, lifetime=60, router=True)
            break
    stop_deadline = min(deadline, time.monotonic() + 3)
    while True:
        try:
            source, destination, packet, opts = receive_request(conn, stop_deadline)
        except TimeoutError:
            return  # Release is best effort. The guest checks local withdrawal.
        if opts.get(53) == b"\x07":
            require(source == LEASE_IP and destination == SERVER_IP and packet[12:16] == LEASE_IP,
                    "invalid DHCP release after SIGTERM")
            return


def serve(conn, deadline, check_stop):
    discover_xid = None
    selecting_count = 0
    stale_selection = None
    renewed = False
    stale_request = None
    last_ack = 0
    rebind_request = None
    while rebind_request is None:
        source, destination, packet, opts = receive_request(conn, deadline)
        kind = opts.get(53)
        if kind == b"\x01":
            require(source == ZERO and destination == BCAST_IP and packet[12:16] == ZERO and packet[10] & 128,
                    "DISCOVER must use the scoped bootstrap source")
            if stale_selection is not None:
                require(packet[4:8] != stale_selection[4:8], "restarted discovery reused the timed-out transaction")
            discover_xid = packet[4:8]
            send_dhcp(conn, packet, 2)
        elif kind == b"\x03" and opts.get(54) == SERVER_IP:
            require(source == ZERO and destination == BCAST_IP and opts.get(50) == LEASE_IP and
                    discover_xid == packet[4:8] and packet[12:16] == ZERO,
                    "selecting REQUEST must retain the discovery transaction")
            selecting_count += 1
            if selecting_count == 1:
                send_dhcp(conn, packet, 6)
            elif selecting_count == 2:
                stale_selection = packet
                continue
            elif selecting_count == 3:
                # The timed-out selection would already have expired this
                # short address grant. Only the new transaction can bind it.
                send_dhcp(conn, stale_selection, 5, unicast=True, lifetime=SHORT_LEASE, router=True)
                send_dhcp(conn, packet, 5, unicast=True, lifetime=SHORT_LEASE)
                last_ack = time.monotonic()
            else:
                raise ValueError("client unexpectedly restarted DHCP selection")
        elif kind == b"\x03":
            require(selecting_count == 3 and source == LEASE_IP and packet[12:16] == LEASE_IP and
                    50 not in opts and 54 not in opts, "invalid renewal or rebind REQUEST")
            require(packet[4:8] != discover_xid, "renewal reused the discovery transaction ID")
            if not renewed:
                require(destination == SERVER_IP, "the first renewal must be a server unicast")
                send_dhcp(conn, packet, 5, unicast=True, router=True)
                renewed = True
                last_ack = time.monotonic()
            elif destination == BCAST_IP:
                require(stale_request and stale_request[4:8] != packet[4:8],
                        "rebinding must use a fresh transaction")
                send_dhcp(conn, stale_request, 5, unicast=True, lifetime=60, router=True)
                rebind_request = packet
            else:
                stale_request = packet
    # Track the current rebind transaction and deliver its ACK after expiry.
    late = last_ack + LEASE + 1
    pending_discover = None
    while time.monotonic() < late:
        try:
            _, destination, packet, opts = receive_request(conn, late)
        except TimeoutError:
            break
        if destination == BCAST_IP and opts.get(53) == b"\x03":
            rebind_request = packet
        elif destination == BCAST_IP and opts.get(53) == b"\x01":
            pending_discover = packet
    send_dhcp(conn, rebind_request, 5, unicast=True, lifetime=60, router=True)
    if check_stop:
        serve_stop(conn, deadline, pending_discover)
    print("DHCPv4 peer NAK, acquisition, renewal and rebinding: PASS", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port_file", type=Path)
    parser.add_argument("timeout", type=int)
    parser.add_argument("--check-stop", action="store_true", help="offer a second lease for the signal cleanup test")
    args = parser.parse_args()
    deadline = time.monotonic() + args.timeout
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        temporary = args.port_file.with_suffix(".tmp")
        temporary.write_text(str(listener.getsockname()[1]))
        temporary.replace(args.port_file)
        listener.settimeout(args.timeout)
        conn, _ = listener.accept()
        with conn:
            serve(conn, deadline, args.check_stop)


if __name__ == "__main__":
    main()
