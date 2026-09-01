#!/usr/bin/env python3
"""
The other end of a Wake-on-LAN packet, for the bench.

A magic packet is a UDP broadcast, and SLIRP has no broadcast domain: the
copy cap_wol sends to 255.255.255.255 leaves the guest and reaches nothing.
What the emulator can carry is the unicast copy cap_wol also sends to the
device's last known address, which on the bench is 10.0.2.2 - this host. So
this listens on the WoL port, checks each datagram against the format the NICs
expect (six 0xFF, then one MAC sixteen times), and writes one line per packet
that a test can grep for.

What that proves: the panel decided to wake the TV, built the packet
correctly, and addressed it to the MAC it had learned. What it cannot prove:
that the broadcast copy would cross a real segment, or that a real TV would
wake. Neither is reachable from user-mode networking, and the test says so.

    python3 wol_listener.py [port]         default 9, root in the pod
"""
# @req PLG-17
import socket
import sys


def parse(data):
    if len(data) < 102 or data[:6] != b"\xff" * 6:
        return None
    mac = data[6:12]
    if data[6:102] != mac * 16:
        return None
    return ":".join(f"{b:02x}" for b in mac)


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 9
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", port))
    print(f"wol: listening on 127.0.0.1:{port}", flush=True)
    while True:
        data, addr = sock.recvfrom(2048)
        mac = parse(data)
        if mac:
            print(f"wol: magic {mac} from {addr[0]}:{addr[1]} ({len(data)} bytes)",
                  flush=True)
        else:
            print(f"wol: MALFORMED {len(data)} bytes from {addr[0]}:{addr[1]}",
                  flush=True)


if __name__ == "__main__":
    sys.exit(main())
