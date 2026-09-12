#!/usr/bin/env python3
"""A Samsung television's remote CHANNEL, and only that.

The fuller mock is the reference implementation's - the one
plugin/test/test_samsung_loop.sh drives, with TLS on :8002, UPnP on :9197 and
an app catalogue. It lives in a clone outside this repository and is not in a
lab image, so a case that needed it could not run in a fresh lab; this is the
channel half, in the tree, for the one case that needs a peer rather than a
whole television. If the reference mock is to hand, it is the better bench and
test_samsung_loop.sh is how to point at it.

What this is for: samsung-tv-wasm's module opens a websocket, waits for the
set's first message, and decides what it means. Under QEMU the panel's guest
reaches this process at 10.0.2.2 through slirp, so the wait is a real socket
wait on a real peer rather than a timer the test controls - which is the only
way the suspension being measured is the one that would happen to a TV.

Nothing is served on :8002 by design: that absence is what puts the module
through chan_open's TLS-to-plain downgrade. It follows that the pinned-TLS
half of chan_open is NOT on this bench - the reference mock's :8002 is.

Hand-rolled rather than `websockets`: the lab image carries no pip, and the
server half of one text-frame conversation is the fifty lines below. Client
frames are masked and server frames are not, which is the whole of the
asymmetry.

  mock_tv_chan.py --port 8001 --prompt 4 --outcome connect

`--prompt N` is the owner taking N seconds to press Allow: the set accepts the
upgrade and then says nothing, which is what puts the module through N
suspensions of its own thirty-second loop before the answer arrives.
"""
import argparse
import base64
import hashlib
import socket
import struct
import sys
import threading
import time

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def accept_key(key):
    return base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()


def read_request(sock):
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = sock.recv(1024)
        if not chunk:
            return None
        buf += chunk
        if len(buf) > 8192:
            return None
    return buf.decode("latin-1")


def send_text(sock, text):
    body = text.encode()
    head = bytearray([0x81])
    n = len(body)
    if n < 126:
        head.append(n)
    elif n < 65536:
        head.append(126)
        head += struct.pack(">H", n)
    else:
        head.append(127)
        head += struct.pack(">Q", n)
    sock.sendall(bytes(head) + body)


def recv_exact(sock, n):
    """Exactly n bytes, or None if the peer closed before sending them all -
    a TCP segment boundary can split any of a frame's fixed-size fields
    (head, extended length, mask) same as it can split the payload."""
    buf = b""
    while len(buf) < n:
        part = sock.recv(n - len(buf))
        if not part:
            return None
        buf += part
    return buf


def read_frame(sock, timeout):
    """One client frame as (opcode, payload), or None on timeout or close."""
    sock.settimeout(timeout)
    try:
        head = recv_exact(sock, 2)
        if head is None:
            return None
        op = head[0] & 0x0F
        masked = head[1] & 0x80
        n = head[1] & 0x7F
        if n == 126:
            ext = recv_exact(sock, 2)
            if ext is None:
                return None
            n = struct.unpack(">H", ext)[0]
        elif n == 127:
            ext = recv_exact(sock, 8)
            if ext is None:
                return None
            n = struct.unpack(">Q", ext)[0]
        mask = b"\0\0\0\0"
        if masked:
            mask = recv_exact(sock, 4)
            if mask is None:
                return None
        data = recv_exact(sock, n)
        if data is None:
            return None
        if masked:
            data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        return op, data
    except socket.timeout:
        return None


def serve_one(sock, a):
    req = read_request(sock)
    if req is None:
        return
    line = req.split("\r\n")[0]
    key = ""
    for h in req.split("\r\n"):
        if h.lower().startswith("sec-websocket-key:"):
            key = h.split(":", 1)[1].strip()
    print(f"mock-tv: {line}", flush=True)
    known = "token=" in line
    sock.sendall(
        ("HTTP/1.1 101 Switching Protocols\r\n"
         "Upgrade: websocket\r\nConnection: Upgrade\r\n"
         f"Sec-WebSocket-Accept: {accept_key(key)}\r\n\r\n").encode())

    # A set that already knows this panel answers at once; one that does not is
    # showing its prompt, and says nothing until the owner has pressed Allow.
    wait = 0.0 if known else float(a.prompt)
    if wait:
        print(f"mock-tv: prompt up, {wait:g}s before the owner answers",
              flush=True)
        time.sleep(wait)
    if a.outcome == "connect":
        token = "" if known else f',"token":"{a.token}"'
        send_text(sock, '{"event":"ms.channel.connect","data":{"clients":[]'
                        + token + "}}")
    elif a.outcome == "unauthorized":
        send_text(sock, '{"event":"ms.channel.unauthorized"}')
    else:
        print("mock-tv: silent - the prompt is never answered", flush=True)
    print(f"mock-tv: answered {a.outcome}", flush=True)

    # Whatever the panel sends afterwards is a key. Echoing nothing is what a
    # real set does; printing it is how the test sees the key arrive.
    while True:
        got = read_frame(sock, 60)
        if got is None:
            break
        op, data = got
        if op == 8:
            break
        if op == 1:
            print(f"mock-tv: key {data.decode('utf-8', 'replace')}", flush=True)
    sock.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8001)
    ap.add_argument("--prompt", type=float, default=4.0)
    ap.add_argument("--token", default="30021384")
    ap.add_argument("--outcome", default="connect",
                    choices=["connect", "unauthorized", "silent"])
    a = ap.parse_args()
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", a.port))
    srv.listen(4)
    print(f"mock-tv: listening on :{a.port}, outcome {a.outcome}, "
          f"prompt {a.prompt:g}s", flush=True)
    while True:
        conn, addr = srv.accept()
        print(f"mock-tv: connection from {addr[0]}", flush=True)
        threading.Thread(target=serve_one, args=(conn, a), daemon=True).start()


if __name__ == "__main__":
    sys.exit(main())
