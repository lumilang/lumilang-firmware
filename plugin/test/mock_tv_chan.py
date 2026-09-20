#!/usr/bin/env python3
"""A Samsung television: the remote channel, the app catalogue and the volume.

The fuller mock is the reference implementation's - the one
plugin/test/test_samsung_loop.sh drives, with TLS on :8002 and device info on
:8001. It lives in a clone outside this repository and is not in a lab image,
so a case that needed it could not run in a fresh lab; this is the half the
in-tree cases need, for the cases that need a peer rather than a whole
television. If the reference mock is to hand, it is the better bench and
test_samsung_loop.sh is how to point at it.

Three surfaces, because samsung-tv-wasm's module now reaches three:

  :8001  the remote channel (a websocket upgrade), and - on the same port,
         which is what a real set does - the REST catalogue the module's
         tv_apps() probes and tv_launch() posts to. The branch between them
         is whether the request carried a Sec-WebSocket-Key.
  :9197  RenderingControl1's GetVolume and GetMute, which tv_volume() reads
         because the remote channel never says what a key did.

Device info (`GET /api/v2/`) is deliberately NOT served. The module has no
bridge that could read a reply that size - a real set's is 1276 bytes and
cap_https refuses rather than truncates - so a mock that answered it would be
modelling a call nothing in this plugin makes. chan.c's own https imports
carry the argument.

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
    """The head, and whatever of the body arrived with it.

    Returns (head, leftover). The split matters: one recv() routinely carries
    a POST's head and its body together, and a handler that then went back to
    the socket for the body would block for bytes already in hand. Worse, a
    handler that skipped the body entirely would leave unread data on the
    socket, and close() with unread input sends RST - which discards the
    reply that was already written. Both failures look identical from the
    client: a request that times out having received nothing."""
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = sock.recv(1024)
        if not chunk:
            return None, b""
        buf += chunk
        if len(buf) > 8192:
            return None, b""
    head, _, rest = buf.partition(b"\r\n\r\n")
    return (head + b"\r\n\r\n").decode("latin-1"), rest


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


# The catalogue slots this set claims to have, as indices into chan.c's own
# APPS table. Two installed and the rest missing is enough to tell a real
# probe from one that answered the same for everything: the mask a panel ends
# up with is checkable, and the misses exercise the `"status":404` path an
# installed app must not take.
INSTALLED = {0, 4}

APP_IDS = ["3201907018807", "111299001912", "3201910019365", "3201901017640",
           "3201606009684", "3201807016597", "3201512006963", "3201709017875",
           "3202203026841"]


def http_reply(sock, body, ctype="application/json"):
    """A reply with a real Content-Length, because that is the field
    cap_https reads to decide whether a response fits before it reads a byte
    of it (cap_https.h). A chunked answer here would exercise the wrong
    path."""
    payload = body.encode()
    sock.sendall(("HTTP/1.1 200 OK\r\n"
                  f"Content-Type: {ctype}\r\n"
                  f"Content-Length: {len(payload)}\r\n"
                  "Connection: close\r\n\r\n").encode() + payload)


def close_politely(sock):
    """Half-close, drain, then close.

    A plain close() on a socket that still has unread inbound bytes makes the
    kernel send RST, and an RST discards whatever is still sitting in the send
    buffer - so a reply that sendall() accepted a microsecond earlier never
    reaches the client, which sees a connection that produced nothing. That is
    not hypothetical: it is what this mock did to every :9197 request until
    the drain below was added, while its own log cheerfully recorded the
    answer it had "sent". shutdown(SHUT_WR) sends FIN so the client knows the
    body is complete, and the read loop then consumes anything still in
    flight so the final close is orderly."""
    try:
        sock.shutdown(socket.SHUT_WR)
        sock.settimeout(2)
        while sock.recv(4096):
            pass
    except OSError:
        pass
    finally:
        sock.close()


def read_body(sock, req, leftover):
    """Content-Length bytes, counting what already came in with the head."""
    n = 0
    for h in req.split("\r\n"):
        if h.lower().startswith("content-length:"):
            n = int(h.split(":", 1)[1].strip())
    if n <= 0:
        return ""
    body = leftover[:n]
    if len(body) < n:
        more = recv_exact(sock, n - len(body))
        if more is None:
            return body.decode("latin-1")
        body += more
    return body.decode("latin-1")


def serve_rest(sock, req, line, leftover):
    """:8001's plain-HTTP surface - the app catalogue probe and the launch.
    The remote channel shares this port, so this is the branch taken when the
    request is not a websocket upgrade."""
    path = line.split(" ")[1] if len(line.split(" ")) > 1 else ""
    method = line.split(" ")[0]
    if method == "POST":
        read_body(sock, req, leftover)
    app_id = path.rsplit("/", 1)[-1] if "/api/v2/applications/" in path else ""
    if not app_id:
        # Anything else on :8001 - device info among it - is deliberately not
        # served: samsung-tv-wasm's module has no bridge that could read a
        # reply that size (see chan.c's https imports), so a mock that
        # answered would be modelling a call nothing makes.
        http_reply(sock, '{"status":404}')
        print(f"mock-tv: 404 {path}", flush=True)
        return
    idx = APP_IDS.index(app_id) if app_id in APP_IDS else -1
    if idx in INSTALLED:
        # An installed app's body carries its "version"; that is the string
        # native probe_apps() scans for and the module transcribes.
        http_reply(sock, '{"id":"%s","name":"App","running":false,'
                         '"version":"1.0.0","visible":true}' % app_id)
        print(f"mock-tv: {method} app {idx} installed", flush=True)
    else:
        http_reply(sock, '{"status":404}')
        print(f"mock-tv: {method} app {idx} absent", flush=True)


def serve_upnp(sock, a):
    """:9197's RenderingControl1 - GetVolume and GetMute, the two reads the
    remote channel cannot answer for itself."""
    req, leftover = read_request(sock)
    if req is None:
        sock.close()
        return
    read_body(sock, req, leftover)
    action = ""
    for h in req.split("\r\n"):
        if h.lower().startswith("soapaction:"):
            action = h.split("#", 1)[-1].strip().strip('"')
    if action == "GetVolume":
        el, val = "CurrentVolume", a.volume
    elif action == "GetMute":
        el, val = "CurrentMute", 0
    else:
        # A fault carries <errorCode> and no reading, which is the shape
        # tv_soap_value()'s scan refuses before it looks for a number.
        http_reply(sock, '<?xml version="1.0"?><s:Envelope><s:Body><s:Fault>'
                         "<errorCode>401</errorCode></s:Fault></s:Body>"
                         "</s:Envelope>", "text/xml")
        print(f"mock-tv: upnp fault for {action!r}", flush=True)
        close_politely(sock)
        return
    http_reply(sock, '<?xml version="1.0"?><s:Envelope '
                     'xmlns:s="http://schemas.xmlsoap.org/soap/envelope/">'
                     "<s:Body><u:%sResponse><%s>%d</%s></u:%sResponse>"
                     "</s:Body></s:Envelope>"
                     % (action, el, val, el, action), "text/xml")
    print(f"mock-tv: upnp {action} -> {val}", flush=True)
    close_politely(sock)


def serve_one(sock, a):
    req, leftover = read_request(sock)
    if req is None:
        return
    line = req.split("\r\n")[0]
    key = ""
    for h in req.split("\r\n"):
        if h.lower().startswith("sec-websocket-key:"):
            key = h.split(":", 1)[1].strip()
    print(f"mock-tv: {line}", flush=True)
    if not key:
        serve_rest(sock, req, line, leftover)
        close_politely(sock)
        return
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
    ap.add_argument("--upnp-port", type=int, default=9197)
    ap.add_argument("--volume", type=int, default=14)
    a = ap.parse_args()

    def listener(port, handler):
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("0.0.0.0", port))
        srv.listen(4)
        while True:
            conn, addr = srv.accept()
            print(f"mock-tv: connection from {addr[0]} on :{port}", flush=True)
            threading.Thread(target=handler, args=(conn, a),
                             daemon=True).start()

    # Two ports, because a real set has them: the channel and the REST
    # surface share :8001, and RenderingControl1 is its own service on :9197.
    threading.Thread(target=listener, args=(a.upnp_port, serve_upnp),
                     daemon=True).start()
    print(f"mock-tv: listening on :{a.port} and :{a.upnp_port}, outcome "
          f"{a.outcome}, prompt {a.prompt:g}s, volume {a.volume}", flush=True)
    listener(a.port, serve_one)


if __name__ == "__main__":
    sys.exit(main())
