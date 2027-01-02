#!/usr/bin/env python3
"""A broker, or a line, that answers nothing must be noticed: the link's keepalive, on the booted esp32s3 bench (DEV-24).

    python3 panel/test/qemu_dead_broker.py [--work DIR] [--no-build] [--wss] [--keepalive S] [--only CASE ...]

The bench of qemu_ota_https.py (the NIC, unsigned) in the clock of the lab, its link built with a keepalive of `--keepalive` seconds
(10; the image people get has 60: run it once with 60), dialling a door in front of the test's router: mqtt://, or with --wss a
paired server's wss://. The door can go dead in four ways, and after each the broker is healthy again:
  deaf     it keeps the connection open and answers nothing, pings included;
  dark     packets vanish with no end of the connection, as behind a router that is off (the emulator holds every packet
           back, a filter-buffer on its network; its link stays up, so nothing but the silence tells the panel);
  half     it sends half of a message and stops;
  nologin  it accepts a connection and never answers the login.
For each: the seconds until the panel drops the line (within two keepalives; a login that is never answered within two of the
dial's own waits, DIAL seconds each, since the MQTT client waits a second time when the first wait ends a tick early), what
stands on the screen meanwhile, the seconds from the broker's return until a screen sent meanwhile is drawn (within a minute),
and that the panel did not restart.
A tinylab or a full lab; DEAD_BROKER_PORT (default 18881, and the one after it). Exit 0 when every check passed.

@req DEV-24
"""
import argparse
import base64
import hashlib
import json
import os
import re
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "panel" / "test"), str(ROOT / "plugin")]
import qemu_ota_https as bench  # noqa: E402  - its flash file and check()
from qemu_ota_https import Board  # noqa: E402
from mqtt_router import Router  # noqa: E402

PORT = int(os.environ.get("DEAD_BROKER_PORT", "18881"))
DOOR, PLAIN = PORT, PORT + 1
HOST = "10.0.2.2"
THREADS = ("-accel", "tcg,thread=single")   # as qemu_ota_starved.py: with a thread a core the console goes quiet now and then


def check(ok, what):
    bench.check(ok, what)
    return bool(ok)


DIAL = 15   # MQTT_LINK_DIAL_MS, the longer of the two: esp-mqtt's own is 10 s
CASES = ("deaf", "dark", "half", "nologin")
RESTART = r"rst:0x|ESP-ROM:|Guru Meditation|abort\(\)|Rebooting"
SAID = r"^[EW] \(\d+\) (mqtt\w*|MQTT\w*|transport\w*|esp-tls\w*|websocket\w*|mqtt-link)[:. ]"


class Door:
    """What the panel dials: each connection goes on to the router, until the door is told to go dead.

    `mode`: "pass"; "deaf": nothing goes either way; "half": the next document goes half, then deaf; "nologin": a connection is
    taken, over wss its TLS and upgrade too, and nothing it says is answered. A connection that was ever dead stays dead: the
    healthy broker is met on a new one. `events`: (seconds, what, connection number)."""

    def __init__(self, context):
        self.context, self.mode, self.events, self.lines, self.lock = context, "pass", [], [], threading.Lock()
        self.door = socket.create_server(("127.0.0.1", DOOR))
        threading.Thread(target=self.accepts, daemon=True).start()

    def accepts(self):
        while True:
            connection = self.door.accept()[0]
            connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            line = {"number": len(self.lines), "raw": connection, "dead": self.mode != "pass", "write": threading.Lock()}
            self.lines.append(line)
            self.note("taken", line)
            threading.Thread(target=self.serves, args=(line,), daemon=True).start()

    def note(self, what, line):
        self.events.append((time.monotonic(), what, line["number"]))

    def since(self, when, what=None):
        return [event for event in self.events if event[0] >= when and what in (None, event[1])]

    def set(self, mode):
        """Every connection there is goes dead with the door; none comes back to life."""
        with self.lock:
            self.mode = mode
            for line in self.lines:
                line["dead"] |= mode in ("deaf", "nologin")

    def hang_up(self):
        for line in self.lines:
            try:
                line.get("panel", line["raw"]).shutdown(socket.SHUT_RDWR)   # wrapped for TLS, the first one is no socket any more
            except OSError:
                pass

    def frames(self, line):
        """The panel's next bytes of MQTT; b"" when it closed."""
        connection = line["panel"]
        if not self.context:
            return connection.recv(65536)
        while True:
            head = self.exactly(connection, 2)
            size = head[1] & 0x7F
            size = struct.unpack(">H", self.exactly(connection, 2))[0] if size == 126 else struct.unpack(">Q", self.exactly(connection, 8))[0] if size == 127 else size
            mask = self.exactly(connection, 4) if head[1] & 0x80 else b"\0\0\0\0"
            data = bytes(byte ^ mask[at % 4] for at, byte in enumerate(self.exactly(connection, size)))
            if head[0] & 0x0F == 8:
                return b""
            if head[0] & 0x0F == 9 and not line["dead"]:
                self.sends(line, data, 0x8A)
            if head[0] & 0x0F in (0, 1, 2) and data:
                return data

    @staticmethod
    def exactly(connection, count):
        data = b""
        while len(data) < count:
            part = connection.recv(count - len(data))
            if not part:
                raise EOFError
            data += part
        return data

    def sends(self, line, data, kind=0x82):
        if self.context:
            size = len(data)
            data = bytes([kind]) + (bytes([size]) if size < 126 else b"\x7e" + struct.pack(">H", size) if size < 65536 else b"\x7f" + struct.pack(">Q", size)) + data
        with line["write"]:
            line["panel"].sendall(data)

    def serves(self, line):
        broker = None
        try:
            line["panel"] = self.context.wrap_socket(line["raw"], server_side=True) if self.context else line["raw"]
            if self.context:
                head = b""
                while b"\r\n\r\n" not in head:
                    head += self.exactly(line["panel"], 1)
                key = next(part.split(b":", 1)[1].strip() for part in head.split(b"\r\n") if part.lower().startswith(b"sec-websocket-key"))
                accept = base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
                line["panel"].sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: "
                                      + accept + b"\r\nSec-WebSocket-Protocol: mqtt\r\n\r\n")
            broker = socket.create_connection(("127.0.0.1", PLAIN))
            threading.Thread(target=self.down, args=(line, broker), daemon=True).start()
            while data := self.frames(line):
                if data[0] >> 4 == 1:
                    self.note("login", line)
                if not line["dead"]:
                    broker.sendall(data)
        except (EOFError, OSError, ssl.SSLError, StopIteration):
            pass
        self.note("closed", line)   # by the panel, or by hang_up()
        for end in (broker, line["raw"]):
            try:
                end and end.close()
            except OSError:
                pass

    def down(self, line, broker):
        try:
            while data := broker.recv(65536):
                with self.lock:
                    half = self.mode == "half" and b"/doc" in data and not line["dead"]
                    if half:
                        self.mode, line["dead"] = "deaf", True
                        for other in self.lines:
                            other["dead"] = True
                if half:
                    self.sends(line, data[:len(data) // 2])
                    self.note("half", line)
                elif not line["dead"]:
                    self.sends(line, data)
        except (OSError, ssl.SSLError):
            pass


def certificates(work):
    """One throwaway authority and a certificate of its for HOST; the servers' context. As qemu_slow_lines.py's."""
    import datetime
    import ipaddress
    from cryptography import x509
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    from qemu_cert_dates import bundle_hex, make_authority
    authority, key = make_authority(), ec.generate_private_key(ec.SECP256R1())
    now = datetime.datetime.now(datetime.timezone.utc)
    certificate = (x509.CertificateBuilder().subject_name(x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, HOST)]))
                   .issuer_name(authority[1].subject).public_key(key.public_key()).serial_number(7)
                   .not_valid_before(now - datetime.timedelta(days=2)).not_valid_after(now + datetime.timedelta(days=30))
                   .add_extension(x509.SubjectAlternativeName([x509.DNSName(HOST), x509.IPAddress(ipaddress.ip_address(HOST))]), critical=False)
                   .sign(authority[0], hashes.SHA256()))
    (work / "ca.pem").write_bytes(authority[1].public_bytes(serialization.Encoding.PEM))
    (work / "server.pem").write_bytes(certificate.public_bytes(serialization.Encoding.PEM) + key.private_bytes(
        serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
    (work / "testca").write_text(bundle_hex(authority))


def build(work, name, wss, keepalive):
    directory = ROOT / "panel" / "sets" / "esp32s3" / name
    shutil.rmtree(directory, ignore_errors=True)   # CMake reads the environment once
    environment = dict(bench.bench_environment(), PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_TREE_DUMP="1", PANEL_OTA_KEY="",
                       PANEL_STORE_ORIGIN=f"http://{HOST}:9/", PANEL_FIRMWARE_ORIGIN=f"http://{HOST}:9/", PANEL_SIM_BROKER="1",
                       MQTT_LINK_ID="dead", MQTT_LINK_PASS="recorder", MQTT_LINK_BUILD_WINS="1", MQTT_LINK_HEALTH_S="5", MQTT_LINK_KEEPALIVE_S=str(keepalive))
    if wss:
        environment.update(MQTT_LINK_URI=f"wss://{HOST}:{DOOR}/api/lumilang/mqtt", MQTT_LINK_CA=str(work / "ca.pem"), MQTT_LINK_CN=HOST)
    else:
        environment.update(MQTT_LINK_URI=f"mqtt://{HOST}:{DOOR}")
    subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "lumilang-remote", "mqtt-link", "--name", name],
                   cwd=ROOT, env=environment, check=True)
    shutil.copy2(directory / "build" / "panel.bin", work / "panel.bin")


def document(label):
    return json.dumps({"lumilang": 1, "id": "dead", "root": {"type": "col", "id": "root", "width": "fill", "height": "fill",
                       "children": [{"type": "label", "id": label, "text": label}]}}).encode()


def draws(board, label, seconds):
    """Seconds until the panel's tree has `label`, None when it did not come."""
    began = time.monotonic()
    while time.monotonic() - began < seconds:
        if any(label in line for line in board.tree()):
            return time.monotonic() - began
        board.drain(1)
    return None


def line_passes(passes, monitor):
    """The emulator's network lets packets through, or holds every one back for an hour: the link itself stays up."""
    held = {"execute": "object-add", "arguments": {"qom-type": "filter-buffer", "id": "dark", "netdev": "net0", "queue": "all", "interval": 3600000000}}
    with socket.socket(socket.AF_UNIX) as control:
        control.connect(str(monitor))
        reader = control.makefile("r")
        reader.readline()
        for command in ({"execute": "qmp_capabilities"}, {"execute": "object-del", "arguments": {"id": "dark"}} if passes else held):
            control.sendall(json.dumps(command).encode() + b"\n")
            answer = reader.readline()
            while '"event"' in answer:
                answer = reader.readline()
        if "error" in answer:
            sys.exit(f"qemu_dead_broker: the emulator would not {'free' if passes else 'hold'} its packets: {answer}")


def labels(board):
    return [line for line in board.tree() if "before_" in line or "label" in line]


def shown(board):
    return sorted({found for line in board.tree() for found in re.findall(r"(before_\w+|during_\w+|half_of_it)", line)})


def rounded(seconds):
    return None if seconds is None else round(seconds, 1)


def breaks(case, door, router, topic, monitor):
    """The fault of `case` begins."""
    if case == "dark":
        return line_passes(False, monitor)
    door.set(case)
    if case == "half":
        router.inject(topic, document("half_of_it" + "x" * 400), retain=True)
    if case == "nologin":
        door.hang_up()   # it sees that at once, and dials: the dial is what is timed


def dropped(case, door, began, old, said):
    """Seconds until the panel gave the line up (for nologin: how long its unanswered dial stayed open), None while it holds it."""
    if case == "dark":
        return time.monotonic() - began if said else None
    closed = door.since(began, "closed")
    if case == "nologin":
        lives = [end[0] - taken[0] for taken in door.since(began, "taken") for end in closed if end[2] == taken[2]]
        return lives[0] if lives else None
    ends = [event[0] - began for event in closed if event[2] < old]
    return ends[0] if ends else None


def watch(case, board, door, began, start, old, keepalive):
    """Until the panel drops the line: the seconds, what it said, and what the screen showed half a keepalive in."""
    noticed, said, seen = None, None, None
    while time.monotonic() - began < 3 * keepalive + 30 and noticed is None:
        board.drain(1)
        said = said or next((line for line in board.log[start:] if re.search(SAID, line)), None)
        noticed = dropped(case, door, began, old, said)
        if seen is None and time.monotonic() - began > keepalive / 2:
            seen = shown(board)
    return noticed, said and said.strip(), shown(board) if seen is None else seen


def outage(case, number, board, door, router, topic, keepalive, monitor, rows):
    print(f"{number}. {case}", flush=True)
    router.inject(topic, document(f"before_{case}"), retain=True)
    if not check(draws(board, f"before_{case}", 300) is not None, "the panel is on the broker and draws its document"):
        return
    start, began, old, before = len(board.log), time.monotonic(), len(door.lines), labels(board)
    breaks(case, door, router, topic, monitor)
    router.inject(topic, document(f"during_{case}"), retain=True)   # a screen sent meanwhile
    within = max(2 * keepalive, (2 * DIAL + 5) * (case == "nologin"))
    noticed, said, seen = watch(case, board, door, began, start, old, keepalive)
    check(noticed is not None and noticed <= within, f"the panel drops the line in time ({rounded(noticed)} s of {within})")
    meanwhile = labels(board)
    seen.append("its labels as before" if meanwhile == before else f"labels changed: {meanwhile[:3]}")
    print(f"      it said: {str(said)[:140]}; on the screen meanwhile: {seen}", flush=True)
    print("      at the door: " + ", ".join(f"{what} {which} at {when - began:.1f} s" for when, what, which in door.since(began)), flush=True)
    if case == "dark":
        line_passes(True, monitor)
    door.set("pass")
    back = draws(board, f"during_{case}", 240)
    check(back is not None and back <= 60, f"and draws the screen sent meanwhile within a minute of the broker's return ({rounded(back)} s)")
    check(not any(re.search(RESTART, line) for line in board.log[start:]), "the panel did not restart")
    rows.append((case, noticed, back, len(door.since(began, "taken")), seen, str(said)[:100]))


def asked():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", type=Path, default=Path("/tmp/qemu_dead_broker"))
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--wss", action="store_true")
    parser.add_argument("--keepalive", type=int, default=10)
    parser.add_argument("--only", nargs="+", choices=CASES, default=CASES)
    return parser.parse_args()


def served(work):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.maximum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(work / "server.pem")
    return context


def joined(board, router):
    """The id the panel took on the broker, None when it did not come within five minutes."""
    began = time.monotonic()
    while time.monotonic() - began < 300:
        for topic in sorted(router.topics):
            if named := re.fullmatch(r"disp/([^/]+)/up/status", topic):
                return named.group(1)
        board.drain(1)
    return None


def cases(arguments, work, board, door, router, monitor, rows):
    check(board.wait(r"mqtt-link: connecting", 120) is not None, "the bench boots")
    if arguments.wss:
        board.send("TESTCA " + (work / "testca").read_text())
        check(board.wait(r"@@OK TESTCA", 60) is not None, "and takes the test's authority")
    named = joined(board, router)
    if check(named is not None, f"the panel is on the broker over {'wss' if arguments.wss else 'mqtt'} ({named})"):
        for number, case in enumerate(arguments.only, 1):
            outage(case, number, board, door, router, f"disp/{named}/dn/lumilang/doc", arguments.keepalive, monitor, rows)
    check(not any(re.search(r"Guru Meditation|abort\(\)", line) for line in board.log), "no panic")


def main():
    arguments = asked()
    work, name = arguments.work, f"dead{'wss' if arguments.wss else 'plain'}{arguments.keepalive}"
    work.mkdir(parents=True, exist_ok=True)
    if not arguments.no_build:
        certificates(work)
        build(work, name, arguments.wss, arguments.keepalive)
    router = Router(PLAIN)
    router.start()
    door = Door(served(work) if arguments.wss else None)
    monitor = work / "monitor"
    flash = bench.flash_image(work, work / "panel.bin", ROOT / "panel" / "sets" / "esp32s3" / name / "build", ota_rows=[])
    board = Board(flash, icount=None, extra=(*THREADS, "-qmp", f"unix:{monitor},server,nowait"), network="user,id=net0")
    rows = []
    try:
        cases(arguments, work, board, door, router, monitor, rows)
    finally:
        (work / f"console-{name}.log").write_text("\n".join(board.log))
        board.stop()
        router.stop()
    print(f"\n  keepalive {arguments.keepalive} s, {'wss' if arguments.wss else 'mqtt'}: case, s until dropped, s until back, dials, on the screen, what it said")
    for row in rows:
        print("  " + " | ".join(str(round(cell, 1)) if isinstance(cell, float) else str(cell) for cell in row))
    print(f"{len(bench.fails)} failed" if bench.fails else "every check passed", flush=True)
    return 1 if bench.fails else 0


if __name__ == "__main__":
    sys.exit(main())
