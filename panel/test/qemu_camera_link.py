#!/usr/bin/env python3
"""Camera pictures on the booted panel in QEMU esp32s3 (quad PSRAM): how many a second, over how many connections.

    python3 panel/test/qemu_camera_link.py [--no-build] [--size 480x480] [--fps 15] [--cameras 1] [--tls]
                                           [--seconds 30] [--server keep|close|drop] [--raw] [--icount]

This process is the broker and the camera: it sends lumilang-remote a document with camera images and answers their links
as Home Assistant does (JPEG, ETag, a request for the frame it shows held up to 1 s or `hold` ms, 304 with Retry-After).
`--server close` ends the connection after each answer, `drop` ends it unasked every twenty answers. `--tls` serves it with
a certificate of the test's own authority (TESTCA). `--raw` answers an ask for JPEG with bytes that are none, so the panel
must go on with raw pixels. It checks that pictures arrive, that one kept connection carries
them, and that the connection ends once the document has no camera. It prints pictures a second, their bytes, and from
the panel's own log what a fetch took.

QEMU has no radio: no figure here is a board's rate. `--icount` counts instructions (a microsecond is 125) and is slow;
its answers must come at once, so use it with --fps 0, a new picture for each request. Needs Pillow and cryptography
(ESP-IDF's Python has both).

@req PLG-194
"""
import argparse
import io
import json
import os
import re
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from mqtt_recorder import Recorder  # noqa: E402
from qemu_python import Panel, check, fails, merged  # noqa: E402

BROKER_PORT, CAMERA_PORT = 18836, 18837
SET = "camlink"
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET / "build"


def pictures(width, height, count=6):
    """Baseline 4:2:0 JPEGs of quality 75 with a photograph's kind of detail, each another."""
    from PIL import Image, ImageDraw, ImageFilter
    noise = Image.effect_noise((width, height), 60).filter(ImageFilter.GaussianBlur(2))
    made = []
    for index in range(count):
        base = Image.merge("RGB", [noise.rotate(90 * turn).resize((width, height)) for turn in range(3)])
        pen = ImageDraw.Draw(base)
        for line in range(0, width, 23):
            pen.line((line, 0, (line * 3 + index * 40) % width, height), fill=(line % 256, 90, 200 - line % 200), width=2)
        pen.rectangle((index * 20, 10, index * 20 + 60, 70), fill=(240, 160, 32))
        out = io.BytesIO()
        base.save(out, "JPEG", quality=75, subsampling=2)
        made.append(out.getvalue())
    return made


def raw(width, height, shade):
    """The camera link's own raw answer: the renderer's image header, then RGB565 rows."""
    return struct.pack("<BBHHHHH", 0x19, 0x12, 0, width, height, width * 2, 0) + struct.pack("<H", shade * 4321 & 0xFFFF) * (width * height)


class Camera:
    def __init__(self, args):
        self.args, self.lock = args, threading.Lock()
        self.pictures, self.began = {}, time.monotonic()
        self.connections, self.live, self.answers, self.times, self.asked, self.serial, self.turns = 0, 0, {}, [], set(), 0, []
        self.served = {}   # each link's answers, by time

    def picture(self, width, height):
        with self.lock:
            if (width, height) not in self.pictures:
                self.pictures[width, height] = pictures(width, height)
            if not self.args.fps:
                self.serial += 1
                return self.serial, self.pictures[width, height]
        return int((time.monotonic() - self.began) * self.args.fps), self.pictures[width, height]

    def answer(self, query, held):
        """The number and the body for an ask, held up while the panel has the picture of the moment."""
        width, height = int(query["w"]), int(query["h"])
        until = time.monotonic() + min(1000, int(query.get("hold", 1000))) / 1000
        number, bodies = self.picture(width, height)
        while self.args.fps and held == f'"{number}"' and time.monotonic() < until:
            time.sleep(0.002)
            number, bodies = self.picture(width, height)
        if not self.args.raw:
            return number, bodies[number % len(bodies)]
        return number, b"no picture" * 100 if query["fmt"] == "jpeg" else raw(width, height, number)

    def handler(camera):
        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            timeout = 75

            def setup(self):
                super().setup()
                with camera.lock:
                    camera.connections += 1
                    camera.live += 1
                self.count, self.sent = 0, 0.0

            def finish(self):
                with camera.lock:
                    camera.live -= 1
                try:
                    super().finish()
                except OSError:
                    pass

            def do_GET(self):
                query = {key: values[-1] for key, values in parse_qs(self.path.partition("?")[2]).items()}
                held = self.headers.get("If-None-Match")
                if self.sent:
                    camera.turns.append(time.monotonic() - self.sent)
                camera.asked.add((query["fmt"], query.get("hold")))
                number, body = camera.answer(query, held)
                code = 304 if held == f'"{number}"' else 200
                began = time.monotonic()
                self.send_response(code)
                self.send_header("ETag", f'"{number}"')
                if code == 304:
                    self.send_header("Retry-After", "0")
                else:
                    self.send_header("Content-Length", str(len(body)))
                if camera.args.server == "close":
                    self.send_header("Connection", "close")
                    self.close_connection = True
                self.end_headers()
                if code == 200:
                    self.wfile.write(body)
                self.sent = began if code == 200 else 0.0
                self.count += 1
                if camera.args.server == "drop" and self.count == 20:
                    self.close_connection = True
                with camera.lock:
                    camera.answers[code] = camera.answers.get(code, 0) + 1
                    camera.served.setdefault(self.path.partition("?")[0], []).append(time.monotonic())
                    if code == 200:
                        camera.times.append((time.monotonic(), len(body)))

            def log_message(self, *_):
                pass

        return Handler


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        pass   # a panel that ends a connection


class Broker(Recorder):
    """The panel's broker: what is retained for it goes out when it subscribes."""

    def __init__(self, port):
        super().__init__(port)
        self.retained = {}

    def subscribed(self, connection, filters):
        for wanted in filters:
            leaf = wanted.split("/dn/")[-1]
            if leaf in self.retained:
                self.deliver(wanted, self.retained[leaf])


def document(args, cameras, name):
    width, height = args.size
    return json.dumps({"lumilang": 1, "id": name, "root": {
        "type": "col", "width": "fill", "height": "fill", "children": [
            {"type": "image", "id": f"camera{index}", "width": width, "height": height, "alt": "Camera", "src": {"$": f"camera{index}"}}
            for index in range(cameras)] or [{"type": "label", "id": "none", "text": "no camera"}]}}).encode()


def build(args):
    broker = f"mqtt://10.0.2.2:{BROKER_PORT}"
    environment = {key: value for key, value in os.environ.items() if not re.search(r"MQTT_(LINK_)?(CA|CN)$|BUILD_WINS", key)}
    environment.update(PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_SIM_BROKER="1", MQTT_LINK_URI=broker, MQTT_LINK_ID="lab",
                       MQTT_LINK_PASS="recorder", PANEL_MQTT_URI=broker, PANEL_MQTT_USER="lab", PANEL_MQTT_PASS="recorder", PANEL_TREE_DUMP="1",
                       PANEL_STORE_ORIGIN="http://10.0.2.2:18838/")
    subprocess.run([sys.executable, str(ROOT / "plugin/plugc.py"), "--target", "esp32s3", "build", "lumilang-remote", "launcher", "mqtt-link",
                    "--name", SET], env=environment, check=True)


def certify(server, panel):
    """The camera behind TLS 1.2 with a certificate for its address, whose authority the panel is told."""
    import datetime
    import ipaddress
    from cryptography import x509
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    from qemu_cert_dates import bundle_hex, make_authority
    authority, key = make_authority(), ec.generate_private_key(ec.SECP256R1())
    now = datetime.datetime.now(datetime.timezone.utc)
    name = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, "10.0.2.2")])
    certificate = (x509.CertificateBuilder().subject_name(name).issuer_name(authority[1].subject).public_key(key.public_key())
                   .serial_number(7).not_valid_before(now - datetime.timedelta(days=2)).not_valid_after(now + datetime.timedelta(days=30))
                   .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address("10.0.2.2"))]), critical=False)
                   .sign(authority[0], hashes.SHA256()))
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.maximum_version = ssl.TLSVersion.TLSv1_2
    with tempfile.NamedTemporaryFile() as pem:
        pem.write(certificate.public_bytes(serialization.Encoding.PEM) + key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
        pem.flush()
        context.load_cert_chain(pem.name)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    panel.send(f"TESTCA {bundle_hex(authority)}")
    check(panel.wait(r"@@OK TESTCA", 30) is not None, "the panel takes the test's authority")
    panel.send(f"CLOCKSET {int(time.time())}")
    check(panel.wait(r"@@OK CLOCKSET", 30) is not None, "and the clock")


def health(panel):
    panel.send("HEALTH")
    return panel.wait(r"@@HEALTH", 30) or ""


def arguments():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--size", default="320x240", type=lambda text: tuple(int(side) for side in text.split("x")))
    parser.add_argument("--fps", default=15.0, type=float)
    parser.add_argument("--cameras", default=1, type=int)
    parser.add_argument("--seconds", default=30.0, type=float)
    parser.add_argument("--server", default="keep", choices=("keep", "close", "drop"))
    parser.add_argument("--raw", action="store_true")
    parser.add_argument("--tls", action="store_true")
    parser.add_argument("--icount", action="store_true")
    return parser.parse_args()


def middle(values):
    return sorted(values)[len(values) // 2] if values else -1


def watch(panel, camera, args):
    """Pictures for `--seconds`: what came, how fast, over how many connections, and what the panel says of itself."""
    since, seen, already = time.monotonic(), len(panel.log), camera.connections
    health(panel)
    panel.drain(args.seconds)
    took = time.monotonic() - since
    new, opened = [size for at, size in camera.times if at >= since], camera.connections - already
    fetches = [int(found[1]) for line in panel.log[seen:] if (found := re.search(r"net done=ok bytes=\d+ ms=(\d+)", line))]
    print(f"  {len(new) / took:.1f} pictures a second of {middle(new)} bytes; {opened} connections opened in {took:.0f} s; answers {camera.answers}")
    print(f"  a fetch takes {middle(fetches)} ms by the panel's clock; from the first byte sent to the next ask, the picture "
          f"drawn, {middle(camera.turns[len(camera.turns) // 4:]) * 1000:.0f} ms")
    said = health(panel)
    print("  " + said[:600])
    check(len(new) >= 3, "and go on")
    waits = [late - early for times in camera.served.values() for early, late in zip(times, times[1:])]
    check(len(camera.served) == args.cameras and max(waits) < 25,
          f"each camera has its turn before its picture is 30 s old ({len(camera.served)} asked for, the longest wait {max(waits):.1f} s)")
    if args.server == "keep":
        check(opened == 0 and camera.live == 1, f"one connection carries them ({opened} more opened, {camera.live} open)")
    stacks = lambda: [found for line in panel.log if (found := re.search(r'"stk":.*?"plug":\[(\d+),(\d+)\]', line))]
    if not stacks():
        panel.wait(r'"stk":', 40)   # the panel says it twice a minute
    used = max((int(found[1]) for found in stacks()), default=0)
    check(used and used + 1536 <= int(stacks()[0][2]), f"the worker's stack has room ({used} bytes used)")


def judge(panel, camera, broker, args):
    """What was asked for, and that all of it ends with the last camera on the glass."""
    hold = "60" if args.cameras > 1 else None
    check(all(asked[1] == hold for asked in camera.asked), f"held as long as others allow ({sorted(camera.asked, key=str)})")
    if args.raw:
        check(("raw", hold) in camera.asked, "after a JPEG it cannot unpack it asks for raw pixels")
    broker.retained["lumilang/doc"] = document(args, 0, "none")
    topic = next(topic for topic in broker.topics() if topic.endswith("/dn/lumilang/doc"))
    broker.deliver(topic, broker.retained["lumilang/doc"])
    panel.drain(5)
    count = sum(camera.answers.values())
    panel.drain(3)
    check(camera.live == 0 and sum(camera.answers.values()) == count,
          f"with no camera on the glass nothing is asked and nothing is open ({camera.live} open)")
    check(not [line for line in panel.log if "Guru Meditation" in line or "abort()" in line], "nothing restarts the panel")


def main():
    args = arguments()
    if not args.no_build:
        build(args)
    camera, broker = Camera(args), Broker(BROKER_PORT)
    camera.picture(*args.size)
    server = Server(("0.0.0.0", CAMERA_PORT), camera.handler())
    base = f"http{'s' if args.tls else ''}://10.0.2.2:{CAMERA_PORT}/api/lumilang/camera/"
    links = {f"camera{index}": base + f"token{index}" for index in range(args.cameras)}
    broker.retained = {"lumilang/doc": document(args, args.cameras, "cameras"), "lumilang/state": json.dumps(links).encode()}
    panel = Panel(merged(BUILD), icount="shift=3,sleep=off" if args.icount else None)
    try:
        check(panel.wait(r"@@READY", 120) is not None, "the panel boots")
        if args.tls:
            certify(server, panel)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        broker.start()
        limit = time.monotonic() + 90
        while len(camera.times) < 5 and time.monotonic() < limit:
            panel.drain(0.5)
        check(len(camera.times) >= 5, "pictures are fetched")
        watch(panel, camera, args)
        judge(panel, camera, broker, args)
    finally:
        panel.stop()
        broker.stop()
        Path(tempfile.gettempdir(), "qemu_camera_link.log").write_text("\n".join(panel.log))
    print(f"qemu_camera_link: {'FAIL' if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
