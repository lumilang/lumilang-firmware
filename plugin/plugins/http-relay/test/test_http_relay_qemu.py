#!/usr/bin/env python3
"""test_http_relay_qemu.py - http-relay in the emulator against a local HTTP server (NET-5).

Run in a full lab after `PLUG_LINK=openeth espsim build launcher mqtt-link http-relay` (or any set carrying http-relay and a link).
The guest reaches this process at 10.0.2.2. It proves, over the console as the broker would carry it:
  - a 256 KB body arrives through numbered frames of 2048 bytes, in order, byte-exact (sha256), larger than any buffer on the panel;
  - without HACK the stream stops after 4 frames and ends with an error after 10 s; HACK is what keeps the outbox of the MQTT client short;
  - the request's method, headers and binary body reach the server as sent;
  - HEAD, a 404 and a redirect come back as they are;
  - HCANCEL stops an endless body, the server sees the connection close, and the next request works;
  - a server that drops the connection mid-body ends the stream with an error, and the next request works;
  - a second HREQ while one runs is refused; a malformed line is refused by name.
    test_http_relay_qemu.py [--no-boot]
"""
import argparse
import base64
import hashlib
import json
import re
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402

PORT = 41932
BIG = 256 * 1024


def pattern(index, salt=0):
    return bytes(((index * 31 + 7 + salt) & 0xFF) for index in range(index))


class Seen:
    """What the server observed, for the assertions."""
    def __init__(self):
        self.posts = []
        self.endless_closed = threading.Event()
        self.cut_served = 0


seen = Seen()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, status, body, content_type="text/plain", extra=()):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for key, value in extra:
            self.send_header(key, value)
        self.send_header("Connection", "close")
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        if self.path == "/big":
            self.reply(200, pattern(BIG), "application/octet-stream")
        elif self.path == "/small":
            self.reply(200, b"hello", "text/plain; charset=utf-8")
        elif self.path == "/missing":
            self.reply(404, b"nope")
        elif self.path == "/moved":
            self.reply(302, b"moved", extra=[("Location", f"http://10.0.2.2:{PORT}/big")])
        elif self.path == "/endless":
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(1 << 30))
            self.end_headers()
            block = pattern(2048)
            try:
                while True:
                    self.wfile.write(block)
                    time.sleep(0.005)
            except OSError:
                seen.endless_closed.set()
        elif self.path == "/cut":
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", "100000")
            self.end_headers()
            self.wfile.write(pattern(30000))
            self.wfile.flush()
            self.connection.shutdown(2)
        else:
            self.reply(404, b"unknown")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        seen.posts.append({"method": self.command, "x": self.headers.get("X-Test"), "type": self.headers.get("Content-Type"), "body": body})
        self.reply(201, json.dumps({"got": len(body)}).encode(), "application/json")

    do_PUT = do_POST
    do_DELETE = do_POST


def say(line):
    espsim.send(line)


def encode_base64(data):
    return base64.b64encode(data).decode()


def request_line(request_id, method, url, headers=None, body=None):
    header = encode_base64(json.dumps(headers).encode()) if headers else "-"
    body = encode_base64(body) if body else "-"
    say(f"HREQ {request_id} {method} {url} {header} {body}")


def wait_for(pattern, offset, seconds):
    text = espsim.wait_for(pattern, offset, seconds)
    if text is None:
        sys.exit(f"FAIL: no {pattern!r} within {seconds} s; log tail:\n{espsim.log_since(offset)[-1500:]}")
    return text


class Torn(Exception):
    """The emulated UART stuttered a character inside a frame line (see espsim's whole()); the request is asked again."""


STUTTER = re.compile(r"(\S)\1{9,}")
tears = 0


def collect(request_id, offset, seconds, acknowledge=True):
    """The serial text up to the end frame of `rid`, sending HACK for each new frame as the MCP server does."""
    end = re.compile(r'@@HEND \{"rid":"%s"' % re.escape(request_id))
    data = re.compile(r'@@HRES \{"rid":"%s","seq":(\d+),' % re.escape(request_id))
    deadline, acknowledged = time.time() + seconds, -1
    while time.time() < deadline:
        text = espsim.log_since(offset)
        if end.search(text):
            return text
        last = max((int(found.group(1)) for found in data.finditer(text)), default=-1)
        if acknowledge and last > acknowledged:
            say(f"HACK {request_id} {last}")
            acknowledged = last
        time.sleep(0.05)
    sys.exit(f"FAIL: no end frame of {request_id} within {seconds} s; log tail:\n{espsim.log_since(offset)[-1500:]}")


def stream(request_id, offset, seconds=90, acknowledge=True):
    """Reassemble the frames of `rid` since `offset`; fails on a gap, a repeat, a short frame or a total that disagrees, and raises Torn for a line the console garbled."""
    text = collect(request_id, offset, seconds, acknowledge)
    expected, data, end = 0, bytearray(), None
    for line in text.splitlines():
        match = re.match(r"@@(HRES|HEND) (\{.*\})$", line.strip())
        if not match:
            continue
        if STUTTER.search(line):
            raise Torn(line.strip()[:80])
        try:
            frame = json.loads(match.group(2))
        except ValueError:
            raise Torn(line.strip()[:80]) from None
        if frame["rid"] != request_id:
            continue
        if frame["seq"] != expected:
            sys.exit(f"FAIL: {request_id} expected frame {expected}, got {frame['seq']} ({match.group(1)})")
        expected += 1
        if match.group(1) == "HRES":
            try:
                raw = base64.b64decode(frame["b64"], validate=True)
            except ValueError:
                raise Torn(line.strip()[:80]) from None
            if len(raw) != frame["n"] or not 0 < len(raw) <= 2048:
                raise Torn(line.strip()[:80])
            data += raw
        else:
            end = frame
    if end is None:
        raise Torn("the end frame was torn")
    if end["bytes"] != len(data):
        sys.exit(f"FAIL: {request_id} end frame says {end['bytes']} bytes, {len(data)} arrived")
    return bytes(data), end


def fetch(request_id, method, url, headers=None, body=None, seconds=90, acknowledge=True):
    """Sends one HREQ and reassembles its answer, asking again (up to 20 times) when the console tore a frame line."""
    global tears
    for _ in range(20):
        offset = espsim.log_size()
        request_line(request_id, method, url, headers, body)
        try:
            return stream(request_id, offset, seconds, acknowledge)
        except Torn:
            tears += 1
    sys.exit(f"FAIL: {request_id} was torn on the console 20 times running")


def ok(what):
    print(f"ok - {what}")


def cancel_scenario(base):
    """A second HREQ is refused while r4 streams; HCANCEL ends it and the server sees the connection close. Asked again when the console tore a frame."""
    for _ in range(20):
        seen.endless_closed.clear()
        off = espsim.log_size()
        request_line("r4", "GET", base + "/endless")
        wait_for(r'@@HRES \{"rid":"r4","seq":3,', off, 60)
        time.sleep(3)
        assert '"rid":"r4","seq":4,' not in espsim.log_since(off), "the stream went past its window of 4 frames with no HACK"
        off_busy = espsim.log_size()
        request_line("r5", "GET", base + "/small")
        wait_for(r"@@ERR HREQ busy with r4", off_busy, 30)
        say("HCANCEL r4")
        try:
            data, end = stream("r4", off, 60)
            break
        except Torn:
            time.sleep(3)
    else:
        sys.exit("FAIL: r4 was torn on the console 20 times running")
    assert end.get("cancelled") is True and end["bytes"] == len(data) >= 2048, end
    assert seen.endless_closed.wait(30), "the server never saw the connection close"
    return data, end


def unacknowledged_scenario(base):
    """With no HACK the stream stops after its window and ends with an error; the request after it works."""
    data, end = fetch("r10", "GET", base + "/big", seconds=60, acknowledge=False)
    assert end.get("err") and "HACK" in end["err"] and end["bytes"] == len(data) == 4 * 2048, (end, len(data))
    ok(f"with no HACK the stream stops after {end['bytes'] // 2048} frames and ends with: {end['err']}")
    data, end = fetch("r11", "GET", base + "/small")
    assert data == b"hello", (data, end)
    ok("the request after a stream that was never acknowledged works")


def refusal_scenario():
    """A request the plugin cannot take is refused with the reason named."""
    for line, why in (("HREQ r9 PATCH http://h/ - -", "the method is not GET"), ("HREQ r9 GET ftp://h/ - -", "the url does not start with http"),
                      ("HREQ r9 GET http://h/ " + encode_base64(b'{"Host":"x"}') + " -", "set by the client")):
        off = espsim.log_size()
        say(line)
        wait_for(r"@@ERR HREQ .*" + re.escape(why), off, 20)
    ok("malformed requests are refused by name")


def main():
    address_pair = argparse.ArgumentParser()
    address_pair.add_argument("--no-boot", action="store_true", help="the emulator is already running the set")
    first = address_pair.parse_args()
    server = ThreadingHTTPServer(("0.0.0.0", PORT), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    if not first.no_boot:
        subprocess.run(["espsim", "stop"], capture_output=True)
        subprocess.run(["espsim", "start"], check=True, capture_output=True)
        subprocess.run(["espsim", "wait-boot", "--timeout", "180"], check=True)
    base = f"http://10.0.2.2:{PORT}"
    # the link comes up on its own in a set with mqtt-link; give the first request time for DHCP
    off = espsim.log_size()
    request_line("r0", "GET", base + "/small")
    for _ in range(30):
        try:
            data, end = stream("r0", off, 10)
            if end["status"] == 200:
                break
        except (SystemExit, Torn):
            pass
        off = espsim.log_size()
        time.sleep(3)
        request_line("r0", "GET", base + "/small")
    else:
        sys.exit("FAIL: the first request never succeeded: is the link up?")
    assert data == b"hello" and end["type"] == "text/plain; charset=utf-8", (data, end)
    ok("a small GET: body, status 200 and the content type")

    started = time.time()
    data, end = fetch("r1", "GET", base + "/big")
    assert hashlib.sha256(data).digest() == hashlib.sha256(pattern(BIG)).digest() and end["bytes"] == BIG and end["status"] == 200, end
    ok(f"a {BIG // 1024} KB body arrives byte-exact in {end['seq']} numbered frames ({time.time() - started:.1f} s, {tears} console retries)")

    for method in ("POST", "PUT", "DELETE"):
        body = b"\x00bin\xff\x00" + method.encode()
        data, end = fetch("r2", method, base + "/echo", {"X-Test": "hello world", "Content-Type": "application/octet-stream"}, body, 30)
        got = seen.posts[-1]
        assert end["status"] == 201 and json.loads(data) == {"got": len(body)}, (end, data)
        assert got["method"] == method and got["x"] == "hello world" and got["type"] == "application/octet-stream" and got["body"] == body, got
    ok("POST, PUT and DELETE reach the server with their headers and binary body")

    data, end = fetch("r3", "HEAD", base + "/big", seconds=30)
    assert data == b"" and end["status"] == 200 and end["bytes"] == 0 and end["type"] == "application/octet-stream", end
    data, end = fetch("r3", "GET", base + "/missing", seconds=30)
    assert data == b"nope" and end["status"] == 404, end
    data, end = fetch("r3", "GET", base + "/moved", seconds=30)
    assert data == b"moved" and end["status"] == 302, end
    ok("HEAD streams nothing, a 404 keeps its body and a 302 is returned, not followed")

    data, end = cancel_scenario(base)
    ok("a second HREQ while one runs is refused, naming the one that runs")
    ok(f"HCANCEL ends the stream after {end['bytes']} bytes, the connection is closed and the server saw it")
    data, end = fetch("r6", "GET", base + "/small", seconds=30)
    assert data == b"hello", (data, end)
    ok("the request after a cancel works")

    data, end = fetch("r7", "GET", base + "/cut", seconds=90)
    assert end.get("err") and "part way" in end["err"] and 0 < end["bytes"] <= 30000 and end["bytes"] == len(data), end
    ok(f"a server that drops the connection mid-body ends the stream with an error after {end['bytes']} bytes: {end['err']}")
    data, end = fetch("r8", "GET", base + "/small", seconds=30)
    assert data == b"hello", (data, end)
    ok("the request after a lost connection works")

    unacknowledged_scenario(base)
    refusal_scenario()
    print("PASS: http-relay in the emulator")


if __name__ == "__main__":
    main()
