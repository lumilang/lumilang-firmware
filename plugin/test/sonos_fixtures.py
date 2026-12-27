#!/usr/bin/env python3
"""
A Sonos made of captures.

mock_sonos.py is a model of a speaker: it has state, it advances tracks, it
groups. This is not a model of anything. It answers every SOAP action with
the redacted recording of that action in plugin/host/fixtures/sonos-remote, and
every action there is no capture for with the captured fault - which is
what a real speaker does when it is asked something it will not do. It exists
for two things the model cannot give the loop test:

  --mode fixtures   the panel reads exactly what a speaker said, so a parser
                    that works against the mock's tidier XML is checked
                    against the real thing: the 9.6 KB description with
                    AlarmClock's controlURL first, the DIDL escaped inside
                    <TrackMetaData>, a UTF-8 room name.
  --mode fault      every POST is the captured 402 envelope at HTTP 500. The
                    speaker is reachable and refuses everything; the remote
                    has to say so and stay up.

Album art: a whole progressive cover is over the panel's art budget and so is
refused on size before its kind is read. To reach the marker scan the server
hands out the recorded head of one as /art.jpg and rewrites the capture's CDN
URL to point there.

  python3 plugin/test/sonos_fixtures.py --ip 10.0.2.2

Speaks SSDP on :1900 for ZonePlayer:1 so discovery finds it the way it finds
the mock. Logs one line per request to stderr, which is what the test greps.
"""
import argparse
import http.server
import os
import re
import socket
import socketserver
import sys
import threading

ST = "urn:schemas-upnp-org:device:ZonePlayer:1"
RECORDING = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "host", "fixtures", "sonos-remote")


def read(recording, name):
    with open(os.path.join(recording, name), "rb") as capture:
        return capture.read()


def make_handler(recording, ip, port, mode):
    desc = read(recording, "device_description.xml")
    fault = read(recording, "fault.SetVolume.xml")
    art = read(recording, "art_progressive.head.jpg")
    art_url = "http://{0}:{1}/art.jpg".format(ip, port)

    class H(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.0"

        def log_message(self, fmt, *args):  # quiet the default access log
            pass

        def _send(self, data, status=200, ctype="text/xml; charset=\"utf-8\""):
            self.send_response(status)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            sys.stderr.write("  [get] {0}\n".format(self.path))
            if self.path.startswith("/xml/device_description.xml"):
                self._send(desc)
            elif self.path == "/art.jpg":
                self._send(art, ctype="image/jpeg")
            else:
                self._send(b"not here", 404, "text/plain")

        def do_POST(self):
            n = int(self.headers.get("Content-Length") or 0)
            self.rfile.read(n)
            sa = (self.headers.get("SOAPACTION") or "").strip('"')
            # urn:schemas-upnp-org:service:AVTransport:1#Play
            svc = sa.split(":service:")[-1].split(":")[0]
            action = sa.split("#")[-1]
            name = "{0}.{1}.xml".format(svc, action)
            if mode == "fixtures" and os.path.exists(os.path.join(recording, name)):
                body = read(recording, name)
                if action == "GetPositionInfo":
                    # The capture points at Spotify's CDN. Point it here.
                    a = body.find(b"albumArtURI&gt;") + len(b"albumArtURI&gt;")
                    b = body.find(b"&lt;", a)
                    body = body[:a] + art_url.encode() + body[b:]
                sys.stderr.write("  [soap] {0} -> capture\n".format(action))
                self._send(body)
            else:
                sys.stderr.write("  [soap] {0} -> fault 402\n".format(action))
                self._send(fault, 500)

    return H


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def ssdp(recording, ip, port, stop):
    uuid = re.search(rb"<UDN>uuid:([^<]+)</UDN>", read(recording, "device_description.xml")).group(1).decode()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.settimeout(0.5)
    try:
        sock.bind(("", 1900))
    except OSError as e:
        sys.stderr.write("  [ssdp] cannot bind :1900 ({0})\n".format(e))
        return
    reply = ("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age = 1800\r\nEXT:\r\n"
             "LOCATION: http://{0}:{1}/xml/device_description.xml\r\n"
             "SERVER: Linux UPnP/1.0 Sonos/86.2-70230 (ZPS1)\r\n"
             "ST: {2}\r\nUSN: uuid:{3}::{2}\r\n\r\n"
             ).format(ip, port, ST, uuid).encode()
    while not stop.is_set():
        try:
            data, addr = sock.recvfrom(2048)
        except socket.timeout:
            continue
        text = data.decode("utf-8", "replace")
        if text.startswith("M-SEARCH") and ("ZonePlayer:1" in text or
                                            "ssdp:all" in text):
            sys.stderr.write("  [ssdp] answering {0}\n".format(addr[0]))
            sock.sendto(reply, addr)
    sock.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--recording", default=RECORDING)
    ap.add_argument("--ip", default="10.0.2.2")
    ap.add_argument("--port", type=int, default=1400)
    ap.add_argument("--mode", choices=["fixtures", "fault"], default="fixtures")
    ap.add_argument("--no-ssdp", action="store_true")
    a = ap.parse_args()

    stop = threading.Event()
    if not a.no_ssdp:
        threading.Thread(target=ssdp, args=(a.recording, a.ip, a.port, stop),
                         daemon=True).start()
    server = Server(("0.0.0.0", a.port), make_handler(a.recording, a.ip, a.port, a.mode))
    sys.stderr.write("  fixtures from {0}, mode {1}, http://{2}:{3}\n".format(
        a.recording, a.mode, a.ip, a.port))
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    stop.set()


if __name__ == "__main__":
    main()
