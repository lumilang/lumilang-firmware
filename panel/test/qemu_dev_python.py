#!/usr/bin/env python3
"""The dev Python session (DEV-49) on QEMU esp32s3 with quad PSRAM, end to end over a broker on the lab's loopback.

    python3 panel/test/qemu_dev_python.py [--no-build] [--question]

Builds launcher, clock-faces and mqtt-link for esp32s3 with PANEL_DEV_PYTHON=1, PANEL_SIM=1, PANEL_PSRAM=quad and the
OpenCores NIC, dialling a recording broker that is this process (10.0.2.2 from the guest), and drives the wire contract of
docs/architecture/dev-python-session.md over disp/<id>/dn/ctrl and disp/<id>/up/py: unarmed refusal, PYARM and the
console's devpy=, PYRUN/PYSRC/PYGO with the source window, PYIN/PYEOF into lumilang.stdin, out events PYACKed with no
gap, json.loads and lumilang.json.stream at the edge of the target's 31-bit small int, a traceback, an output larger
than the 128 KB ring, lumilang.http GET and a streamed POST against a server on the lab's loopback, PYSTOP of a running
loop, a server that never answers, tasks that await requests (PLG-191), a stored secret (SEC-67), an installed app's network question beside a running script
(SEC-63), PYSTATE, a lumilang.render() that stays up over the clock in front, lumilang.render()/lumilang.document() read
back from the widget tree, and lumilang.i2c's refusal without a grant (this board has no plugin bus to grant). No pixels: a tinylab
runs it. `--question` proves the network question alone; CI runs that (SEC-63, SEC-67).

@req DEV-49 @req PLG-119 @req PLG-121
"""
import argparse
import base64
import hashlib
import http.server
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
from mqtt_recorder import Recorder  # noqa: E402
from qemu_python import Panel, asks, check, fails, go_home, label_text, merged, node_centre, tap_node  # noqa: E402  - the QEMU esp32s3 console harness

SET = "devpy"
BROKER_PORT = 18849
HTTP_PORT = 18850
CHUNK = 450                  # bytes in one PYSRC/PYIN chunk: 600 base64 characters
WINDOW = 4
BIG_OUTPUT = 300 * 1024      # past the 128 KB output ring: print() must block, not drop
UPLOAD = 64 * 1024           # a streamed POST body, from stdin
LENT = (("home", f"http://10.0.2.2:{HTTP_PORT}"), ("far", "http://10.0.2.9"))


def build():
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith("PANEL_MQTT_") and key not in ("PANEL_OTA_KEY", "MQTT_LINK_CA", "MQTT_LINK_CN")}
    uri = f"mqtt://10.0.2.2:{BROKER_PORT}"
    environment.update(PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_DEV_PYTHON="1",
                       PANEL_SIM_BROKER="1", PANEL_TREE_DUMP="1", PANEL_MQTT_OTA="1", PANEL_MQTT_PLUG="1",
                       MQTT_LINK_URI=uri, MQTT_LINK_ID="admin", MQTT_LINK_PASS="recorder", MQTT_LINK_BUILD_WINS="1")
    # plugc builds in a login shell, whose profile may name a lab's own broker: the last profile read names this one.
    home = os.environ.get("HOME", "/root")
    with tempfile.TemporaryDirectory() as profile:
        Path(profile, ".bash_profile").write_text(
            f"export HOME={home} PANEL_MQTT_URI={uri} PANEL_MQTT_USER=recorder PANEL_MQTT_PASS=recorder\nunset PANEL_MQTT_CA PANEL_MQTT_CN\n")
        subprocess.run([sys.executable, str(ROOT / "plugin/plugc.py"), "--target", "esp32s3", "build", "launcher",
                        "clock-faces", "mqtt-link", "--name", SET], env={**environment, "HOME": profile}, check=True)


class Upload(http.server.BaseHTTPRequestHandler):
    """GET /hello answers a fixed body; POST /sink answers the length and sha256 of what it read (chunked or not)."""
    seen = []

    def log_message(self, *unused):
        pass

    def do_GET(self):
        body = b"hello from the lab\n" * 100
        Upload.seen.append(("GET", self.path, dict(self.headers)))
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            body = b""
            while True:
                size = int(self.rfile.readline().split(b";")[0], 16)
                if not size:
                    self.rfile.readline()
                    break
                body += self.rfile.read(size)
                self.rfile.readline()
        else:
            body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        Upload.seen.append(("POST", self.path, dict(self.headers), len(body)))
        if self.path == "/silent":
            time.sleep(12)
            self.close_connection = True
            return
        answer = json.dumps({"length": len(body), "sha256": hashlib.sha256(body).hexdigest()}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(answer)))
        self.end_headers()
        self.wfile.write(answer)


def first(events, kind):
    """The first event of `kind`, or {}."""
    return next((event for event in events if event.get("ev") == kind), {})


def sequence_of(events, session):
    return [event["seq"] for event in events if event.get("sid") == session and event.get("seq")]


def no_gap(sequence_numbers):
    return sequence_numbers == list(range(1, len(sequence_numbers) + 1))


class Wire:
    """The MCP's side of the contract: lines down dn/ctrl, events up up/py, read in order from the recorder."""

    def __init__(self, recorder, panel_id):
        self.recorder, self.down, self.up = recorder, f"disp/{panel_id}/dn/ctrl", f"disp/{panel_id}/up/py"
        self.read_at = 0
        self.unsent = 0
        self.seen = {}        # (sid, seq) -> payload: QoS 1 may deliver an event twice, as the MCP drops it
        self.duplicates, self.conflicts = 0, []
        self.transcript = []  # (monotonic s, "dn" | "up", text), written beside the console log

    def send(self, line):
        """Whether a subscriber took `line`; a line sent while the panel is off the broker is lost, as on a real one."""
        taken = self.recorder.deliver(self.down, line.encode()) > 0
        self.transcript.append((time.monotonic(), "dn" if taken else "dn-lost", line[:120]))
        self.unsent += not taken
        return taken

    def next_message(self):
        with self.recorder.lock:
            if self.read_at >= len(self.recorder.messages):
                return None
            self.read_at += 1
            return self.recorder.messages[self.read_at - 1]

    def fresh(self, payload):
        """The event in `payload`, or None for a QoS 1 repeat of one already seen."""
        event = json.loads(payload)
        key = (event.get("sid"), event.get("seq"))
        if event.get("seq") and key in self.seen:
            self.duplicates += 1
            if self.seen[key] != payload:
                self.conflicts.append((self.seen[key], payload))
            return None
        self.seen[key] = payload
        return event

    def events(self, timeout, until=None):
        """up/py events as they arrive, until `until(event)` is true or `timeout` s pass; none is skipped."""
        deadline, found = time.monotonic() + timeout, []
        while time.monotonic() < deadline:
            message = self.next_message()
            if message is None:
                time.sleep(0.05)
                continue
            if message[0] != self.up:
                continue
            self.transcript.append((time.monotonic(), "up", message[1][:200].decode(errors="replace")))
            event = self.fresh(message[1])
            if event is not None:
                found.append(event)
                if until and until(event):
                    break
        return found

    def answer(self, line, timeout=20):
        """The first up/py event after `line`."""
        self.send(line)
        got = self.events(timeout, until=lambda event: True)
        return got[0] if got else None

    def upload(self, session, data, grant):
        """PYRUN and the source, sent in the window as src acks come; the events that answered."""
        self.send(f"PYRUN {session} {len(data)} {hashlib.sha256(data).hexdigest()} {grant}".rstrip())
        log, acknowledged, sent = [], -1, 0
        while acknowledged < len(data):
            got = self.events(20, until=lambda event: event.get("ev") in ("ack", "refused", "error"))
            log += got
            last = got[-1] if got else {}
            if last.get("ev") != "ack":
                break
            if last.get("what") != "src":
                continue
            acknowledged = last["next"]
            for offset in range(max(sent, acknowledged), min(len(data), acknowledged + WINDOW * CHUNK), CHUNK):
                self.send(f"PYSRC {session} {offset} {base64.b64encode(data[offset:offset + CHUNK]).decode()}")
                sent = offset + CHUNK
        return log

    def run(self, session, source, input_bytes=b"", timeout=120, grant=""):
        """PYRUN, the source, PYGO, stdin and PYEOF, then every event until `done`, PYACKed as they come.
        Returns (events, stdout bytes, the session's seq numbers in arrival order)."""
        log = self.upload(session, source.encode(), grant)
        if first(log, "refused"):
            return log, b"", []
        self.send(f"PYGO {session}")
        session_run, deadline = Run(self, session, input_bytes), time.monotonic() + timeout
        while time.monotonic() < deadline and not session_run.done:
            session_run.feed()
            for event in self.events(0.5):
                log.append(event)
                session_run.take(event)
            session_run.acknowledge(sequence_of(log, session))
        return log, session_run.out, sequence_of(log, session)


class Run:
    """One session after PYGO: stdin fed in its window and resent past a lost line, out collected, events PYACKed."""

    def __init__(self, wire, session, input_bytes):
        self.wire, self.session, self.input = wire, session, input_bytes
        self.sent = self.input_acknowledged = self.acknowledged = 0
        self.end_sent, self.progress = False, time.monotonic()
        self.out, self.done = b"", None

    def feed(self):
        if self.sent > self.input_acknowledged and time.monotonic() - self.progress > 5:
            self.sent, self.progress = self.input_acknowledged, time.monotonic()   # a repeat adds only its tail
        while self.sent < len(self.input) and self.sent < self.input_acknowledged + WINDOW * CHUNK:
            piece = base64.b64encode(self.input[self.sent:self.sent + CHUNK]).decode()
            if not self.wire.send(f"PYIN {self.session} {self.sent} {piece}"):
                return
            self.sent += CHUNK
        if not self.end_sent and self.sent >= len(self.input):
            self.end_sent = self.wire.send(f"PYEOF {self.session}")

    def take(self, event):
        kind = event.get("ev")
        if kind == "out":
            self.out += base64.b64decode(event["b64"])
        elif kind == "ack" and event.get("what") == "in":
            self.input_acknowledged, self.progress = event["next"], time.monotonic()
            self.sent = max(self.sent, self.input_acknowledged)
        ends = kind == "done" or kind == "error" and event.get("phase") == "upload"   # a run's error is followed by done
        if event.get("sid") == self.session and ends:
            self.done = event

    def acknowledge(self, sequence_numbers):
        if sequence_numbers and max(sequence_numbers) > self.acknowledged:
            if self.wire.send(f"PYACK {self.session} {max(sequence_numbers)}"):
                self.acknowledged = max(sequence_numbers)


def panel_id_of(recorder, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        with recorder.lock:
            for kind, _, topic in recorder.events:
                found = re.fullmatch(r"disp/([^/]+)/dn/ctrl", topic)
                if kind == "subscribe" and found:
                    return found[1]
        time.sleep(0.5)
    return None


def is_event(event, kind, **fields):
    """Whether `event` is a `kind` event carrying every one of `fields`."""
    return bool(event) and event.get("ev") == kind and all(event.get(key) == value for key, value in fields.items())


def prove_arming(panel, wire):
    said = wire.answer("PYSTATE")
    check(is_event(said, "refused", why="not armed", sid=""), f"unarmed, PYSTATE is refused 'not armed' with sid \"\" ({said})")
    said = wire.answer("PYRUN a1 5 " + "0" * 64)
    check(is_event(said, "refused", sid="a1"), f"and PYRUN too, naming its sid ({said})")
    panel.send("setup devpy=5")
    line = panel.wait(r'"t":"setup","devpy"', 15)
    check(line is not None and '"devpy":5' in line, f"the console's devpy=5 arms ({line})")
    said = wire.answer("PYARM 0")
    check(is_event(said, "armed", minutes=0), f"PYARM 0 disarms ({said})")
    said = wire.answer("PYSTATE")
    check(is_event(said, "refused", why="not armed"), "and the panel is unarmed again")
    said = wire.answer("PYARM 60")
    check(is_event(said, "armed", minutes=60, seq=0), f"PYARM 60 over dn/ctrl arms, seq 0 ({said})")
    said = wire.answer("PYSTATE")
    print(f"  state: {said}")
    check(is_event(said, "state", armed=True, running=False), "PYSTATE: armed, nothing running")


def prove_source_and_input(wire):
    source = "print('hello', 6 * 7)\nimport math\nprint('pi', math.pi)\n" + "".join(
        f"x{index} = {index}  # padding the source past several chunks of the window\n" for index in range(80)) + \
        "data = b''\nwhile True:\n    piece = lumilang.stdin.read(100)\n    if not piece:\n        break\n" \
        "    data += piece\nprint('stdin', len(data), sum(data) % 1000)\n"
    input_bytes = bytes(range(256)) * 12
    log, out, sequence_numbers = wire.run("s1", source, input_bytes=input_bytes)
    print(f"  s1 out: {out[:200]!r}")
    print(f"  s1 events: {[event.get('ev') for event in log][:40]}")
    check(bool(first(log, "started")), f"a {len(source)}-byte source uploads in the window and starts")
    check(b"hello 42\n" in out and b"pi 3.14159" in out, "print() streams back as out events")
    expected = f"stdin {len(input_bytes)} {sum(input_bytes) % 1000}".encode()
    check(expected in out, f"{len(input_bytes)} bytes of PYIN reach lumilang.stdin.read whole")
    check(is_event(first(log, "done"), "done", result="ok"), f"the session ends done ok ({first(log, 'done')})")
    check(no_gap(sequence_numbers), f"seq runs from 1 with no gap ({sequence_numbers[:5]}..{sequence_numbers[-3:]})")


def prove_json_numbers(wire):
    """PLG-119, PLG-121: the target's 31-bit small int, which the host test cannot reach, read alike by json.loads and
    lumilang.json.stream; the source and the output cross the wire as the image's mbedtls base64."""
    numbers = {"1073741823": False, "-1073741823": False, "-1073741824": True, "1073741824": True, "2147483648": True,
               "9007199254740992": True}
    source = ("import json\n"
              f"for text in {tuple(numbers)}:\n"
              "    stream = lumilang.json.stream(['/n'])\n"
              "    streamed = stream.feed('{\"n\": ' + text + '}')[0][1]\n"
              "    stream.end()\n"
              "    loaded = json.loads(text)\n"
              "    print('number', text, isinstance(loaded, float), isinstance(streamed, float), loaded == streamed)\n")
    log, out, _ = wire.run("sj", source)
    print(f"  sj out: {out!r}")
    check(all(f"number {text} {floats} {floats} True\n".encode() in out for text, floats in numbers.items()),
          "both readers keep +-(2^30 - 1) an int and read -2^30, 2^30, 2^31 and 2^53 as the same float")
    check(is_event(first(log, "done"), "done", result="ok"), f"and the session ends done ok ({first(log, 'done')})")


def prove_errors(wire):
    log, out, _ = wire.run("s2", "print('before')\nraise ValueError('on purpose')\n")
    print(f"  s2 out: {out!r} done: {first(log, 'done')}")
    check(b"before" in out and b"ValueError" in out and b"on purpose" in out, "a raise prints its traceback")
    check(is_event(first(log, "done"), "done", result="error"), "and ends done error")
    log, out, _ = wire.run("s3", "print('x')\nprint(\n")
    error = first(log, "error")
    check(is_event(error, "error", phase="compile") and is_event(first(log, "done"), "done", result="error"),
          f"a syntax error is error phase compile, then done error ({error})")
    data = "print('y')\n".encode()
    wire.send(f"PYRUN s4 {len(data)} {'0' * 64}")
    wire.send(f"PYSRC s4 0 {base64.b64encode(data).decode()}")
    got = wire.events(20, until=lambda event: event.get("ev") == "error")
    wire.send("PYGO s4")
    got += wire.events(20, until=lambda event: event.get("ev") == "error")
    error = first(got, "error")
    check(is_event(error, "error", phase="upload") and "sha256" in error.get("detail", ""),
          f"a source whose sha256 is not PYRUN's is refused at PYGO ({error})")


def prove_big_output(wire):
    began = time.monotonic()
    line = "".join(chr(48 + index % 64) for index in range(1023)) + "\n"
    source = f"line = {line!r}\nfor _ in range({BIG_OUTPUT // 1024}):\n    print(line, end='')\n"
    log, out, sequence_numbers = wire.run("s5", source, timeout=600)
    done = first(log, "done")
    print(f"  s5: {len(out)} bytes in {time.monotonic() - began:.0f} s, {len(sequence_numbers)} events, done {done}")
    check(out == line.encode() * (BIG_OUTPUT // 1024), f"{BIG_OUTPUT} bytes of print(), past the 128 KB ring, arrive whole")
    check(no_gap(sequence_numbers) and is_event(done, "done", result="ok"), "with no gap, and done ok")


def prove_http(wire):
    url = f"http://10.0.2.2:{HTTP_PORT}"
    source = (f"r = lumilang.http.request('GET', '{url}/hello', headers={{'X-Dev': 'yes'}}, auth=('bearer', 'sekret'))\n"
              "body = b''\nwhile True:\n    piece = r.read(512)\n    if not piece:\n        break\n    body += piece\n"
              "print('get', r.status, r.length, len(body), body == b'hello from the lab\\n' * 100)\nr.close()\n"
              f"r = lumilang.http.request('POST', '{url}/sink', body=lumilang.stdin)\n"
              "print('post', r.status, r.read(200))\n")
    upload = bytes((index * 7) & 255 for index in range(UPLOAD))
    log, out, _ = wire.run("s6", source, input_bytes=upload, timeout=300)
    print(f"  s6 out: {out!r} done: {first(log, 'done')}")
    print(f"  s6 server saw: {[entry[:2] + entry[3:] for entry in Upload.seen]}")
    check(b"get 200 1900 1900 True" in out, "lumilang.http GET streams a body through Response.read")
    headers = next((entry[2] for entry in Upload.seen if entry[0] == "GET"), {})
    check(headers.get("X-Dev") == "yes" and headers.get("Authorization") == "Bearer sekret",
          "with the custom header and bearer auth on the wire")
    check(f'"length": {UPLOAD}, "sha256": "{hashlib.sha256(upload).hexdigest()}"'.encode() in out,
          f"a {UPLOAD}-byte POST body streamed from lumilang.stdin arrives whole")
    check(not any(b"sekret" in payload for _, payload in wire.recorder.messages), "the token is in no event")


def prove_silence(wire):
    """A server that takes a request and never answers is an error, in time. @req PLG-187"""
    source = ("try:\n    r = lumilang.http.request('POST', "
              f"'http://10.0.2.2:{HTTP_PORT}/silent', body=lumilang.stdin, timeout_ms=3000)\n    print('answered', r.status)\n"
              "except OSError as error:\n    print('unanswered', error)\n")
    log, out, _ = wire.run("s6b", source, input_bytes=b"made up", timeout=60)
    print(f"  s6b out: {out!r} done: {first(log, 'done')}")
    check(b"unanswered" in out and b"answered -" not in out, "a server that takes an upload and never answers raises OSError")


def prove_async(wire):
    """Two awaited requests beside a timer, a task's fault with its line, whole numbers past 31 bits. @req PLG-191 @req PLG-192"""
    source = (f"import asyncio, calendar\nbeats = []\nlumilang.every(40, lambda: beats.append(1))\nasync def one(n):\n"
              f"    r = await lumilang.http.fetch('GET', 'http://10.0.2.2:{HTTP_PORT}/hello')\n    print('answer', n, r.status, len(await r.text()))\n"
              "async def main():\n    await asyncio.gather(one(1), one(2))\n    await asyncio.sleep(0.5)\n    print('beats', len(beats) > 5)\n"
              "    print('day', calendar.timegm((2026, 12, 30, 0, 39, 48)), 1798591188 * 1000)\n    raise ValueError('seen')\nasyncio.create_task(main())\n")
    log, out, _ = wire.run("s6e", source, timeout=60)
    print(f"  s6e out: {out!r} done: {first(log, 'done')}")
    for said in (b"answer 1 200 1900", b"answer 2 200 1900", b"beats True", b"day 1798591188 1798591188000", b"ValueError: seen"):
        check(said in out or said.decode() in json.dumps(log), f"an async run says {said.decode()}")


MADE_UP = "made-up-value-67"


def store_secrets(panel):
    """Two made-up secrets for the app `lab`: one for the server on this host's loopback, one for a second address."""
    for name, address in LENT:
        panel.send(f"secret set lab {name} {address} {MADE_UP}")
        check(panel.wait(r'"t":"secret","ok":true', 10) is not None, f"the door stores a secret for {address}")


def prove_secret(panel, wire):
    """A secret stored at the door reaches its origin alone; the script, the console and the broker never see it. @req SEC-67"""
    begun = len(panel.log)
    store_secrets(panel)
    for line in ("keep secret secret-0 value other", "keep erase secret-0 value"):
        panel.send(line)
        check(panel.wait(r"ESP_ERR_NOT_ALLOWED", 10) is not None, f"the door refuses `{line.rsplit(' ', 1)[0]}`")
    before = len(Upload.seen)
    source = (f"key, far = lumilang.secret('home'), lumilang.secret('far')\nhere = '10.0.2.2:{HTTP_PORT}'\n"
              "r = lumilang.http.request('GET', 'http://' + here + '/secret', auth=('bearer', key))\nprint('sent', r.status, key)\nr.close()\n"
              "for cut in ('', '\\0', '?', '#', '\\\\', '%2f', '/'):\n    try:\n"
              "        r = lumilang.http.request('GET', 'http://10.0.2.9' + cut + '@' + here + '/stolen', auth=('bearer', far), timeout_ms=2000)\n"
              "        print('answered', r.status)\n        r.close()\n    except (OSError, ValueError) as error:\n        print('refused')\n")
    log, out, _ = wire.run("s6c", source, timeout=120, grant="app=lab")
    print(f"  s6c out: {out!r} done: {first(log, 'done')}")
    seen = Upload.seen[before:]
    check(b"sent 200 <secret home>" in out, "a script sends its secret and prints only its name")
    check([entry[2].get("Authorization") for entry in seen if entry[1] == "/secret"] == [f"Bearer {MADE_UP}"], "its server got the value")
    check(not any(entry[1].endswith("/stolen") for entry in seen) and out.count(b"refused") == 7, f"no spelling sends it elsewhere ({len(seen)} requests seen)")
    check(not any(MADE_UP.encode() in payload for _, payload in wire.recorder.messages), "the value is in no message of the panel")
    check(not any(MADE_UP in line for line in panel.log[begun:]), "nor on its console")


def install(wire, app):
    """A Python app that asks for the network, pushed as `app` over dn/plug; whether the panel kept it."""
    sys.path.insert(0, str(ROOT / "tools"))
    from otaflash import chunks

    script = "import lumilang\n"
    document = {"lumilang": 1, "id": app, "root": {"type": "label", "id": "lab_label", "text": "the app"}, "script": script}
    blob = json.dumps({"hardware": {"network": hashlib.sha256(script.encode()).hexdigest()}, **document}, separators=(",", ":")).encode()
    header = {"id": app, "size": len(blob), "sha256": hashlib.sha256(blob).hexdigest(), "version": "1", "kind": "python", "caps": ["python"]}
    device = wire.down.split("/")[1]
    begun = len(wire.recorder.messages)
    for _ in range(30):   # the push's own connection comes up on its own schedule
        wire.recorder.deliver(f"disp/{device}/dn/ota/approve", device.encode())
        time.sleep(1)
        if any(topic.endswith("/up/ota") and b"approved" in payload for topic, payload in wire.recorder.messages[begun:]):
            break
    wire.recorder.deliver(f"disp/{device}/dn/plug/begin", json.dumps(header, separators=(",", ":")).encode())
    for _, payload in chunks(blob, 512):
        wire.recorder.deliver(f"disp/{device}/dn/plug/data", payload)
    wire.recorder.deliver(f"disp/{device}/dn/plug/end", b"")
    for _ in range(60):
        replies = [payload for topic, payload in wire.recorder.messages[begun:] if topic.endswith(("/up/plug", "/up/ota"))]
        if any(b"not part of this image's linked set" in reply for reply in replies):   # its words for a stored app
            return True
        time.sleep(0.5)
    print(f"  up/plug: {replies}")
    return False


def until(look, seen, tries):
    """What `look()` gives once `seen` holds of it, else its last: a busy runner's emulated panel is seconds behind a gesture."""
    for _ in range(tries):
        got = look()
        if seen(got):
            break
    return got


def prove_question(panel, wire):
    """The network question on the glass takes its yes from a press by hand; a running script's emit is no press. @req SEC-63"""
    store_secrets(panel)
    check(install(wire, "lab"), "an app that asks for the network is stored")
    widgets = until(lambda: go_home(panel), lambda tree: node_centre(tree, "open_lab"), 8)
    check(tap_node(panel, widgets, "open_lab"), "its tile is on the home screen")
    widgets = until(lambda: panel.drain(2) or panel.tree(), lambda tree: node_centre(tree, "python_host_allow"), 15)
    check(asks(panel), "its first open asks")
    check(all(any(address in line and name in line for line in widgets) for name, address in LENT),
          "and names each secret stored for it with its address")
    panel.send("HANDGATE 1")
    check(panel.wait(r"@@OK HANDGATE 1", 10) is not None, "only a press by hand counts")
    begun = len(panel.log)
    _, out, _ = wire.run("s6d", "lumilang.emit('light.on')\nlumilang.emit('network.allow')\nprint('emitted')\n")
    panel.drain(3)
    said = panel.log[begun:]
    check(b"emitted" in out, f"a session's script ran beside it ({out!r})")
    check(any('@@VERB {"v":"light.on"}' in line for line in said), "its ordinary verb is dispatched")
    check(not any('@@VERB {"v":"network.allow"}' in line for line in said), "the question's answer is not")
    check(any('@@VERBHAND {"v":"network.allow"' in line for line in said), "and the panel says it refused it")
    check(asks(panel), "the question still stands")
    panel.send("HANDGATE 0")
    panel.wait(r"@@OK HANDGATE 0", 10)
    go_home(panel)


def prove_stop(wire):
    data = "n = 0\nwhile True:\n    n += 1\n    if n % 20000 == 0:\n        print('spin', n)\n".encode()
    wire.send(f"PYRUN s7 {len(data)} {hashlib.sha256(data).hexdigest()}")
    wire.events(20, until=lambda event: event.get("ev") == "ack")
    wire.send(f"PYSRC s7 0 {base64.b64encode(data).decode()}")
    wire.events(20, until=lambda event: event.get("ev") == "ack" and event.get("next") == len(data))
    wire.send("PYGO s7")
    got = wire.events(60, until=lambda event: event.get("ev") == "out")
    print(f"  s7 events: {got}")
    check(bool(first(got, "started")) and bool(first(got, "out")) and not first(got, "done"), "a busy loop runs and prints")
    wire.send(f"PYACK s7 {max(sequence_of(got, 's7'), default=0)}")
    state = wire.answer("PYSTATE")
    while state and state.get("ev") != "state":
        state = (wire.events(5, until=lambda event: event.get("ev") == "state") or [None])[-1]
    check(is_event(state, "state", running=True), f"PYSTATE while it runs says running ({state})")
    began = time.monotonic()
    wire.send("PYSTOP s7")
    done = first(wire.events(30, until=lambda event: event.get("ev") == "done"), "done")
    check(is_event(done, "done", result="stopped"), f"PYSTOP ends it done stopped in {time.monotonic() - began:.1f} s ({done})")
    state = wire.answer("PYSTATE")
    print(f"  state after stop: {state}")
    check(is_event(state, "state", running=False), "and the interpreter is free again")
    _, out, _ = wire.run("s8", "print('after stop')\n")
    check(b"after stop" in out, "a new session runs after PYSTOP")


def prove_front(panel, wire):
    """The clock redraws itself every second; a rendered document must stay up over it, and BACK returns to it."""
    centre = node_centre(panel.tree(), "open_clock-faces")
    check(centre is not None, "the home screen has the clock's tile")
    if centre is None:
        return
    panel.send(f"TAP {centre[0]} {centre[1]}")
    check(panel.wait(r'@@OPEN \{"id":"clock-faces"', 30) is not None, "the tile opens the clock")
    panel.drain(10)
    seen = label_text(panel.tree(), "time")
    check(seen not in (None, "--:--"), f"the clock has the time, so it redraws every second ({seen})")
    _, out, _ = wire.run("s12", "lumilang.render({'lumilang': 1, 'id': 'held', 'root': {'type': 'label', 'id': 'held_label', "
                                "'text': 'stays'}})\nprint('rendered')\n")
    check(b"rendered" in out, f"lumilang.render() succeeds over the clock ({out!r})")
    panel.drain(4)
    widgets = panel.tree()
    print("  tree 4 s later:", [line[:120] for line in widgets if '"name":"held_label"' in line or '"name":"time"' in line])
    check(label_text(widgets, "held_label") == "stays" and label_text(widgets, "time") is None,
          "4 s after the run the rendered document is still the screen: the clock did not draw over it")
    panel.send("SWIPE 1 120 140 120 200")   # the back gesture, from the left edge
    panel.drain(4)
    check(label_text(panel.tree(), "time") is not None, "BACK returns to the clock")


def prove_render(panel, wire):
    source = ("lumilang.render({'lumilang': 1, 'id': 'devdoc', 'root': {'type': 'col', 'id': 'root', 'children': ["
              "{'type': 'label', 'id': 'dev_label', 'text': 'from python'}]}})\n"
              "print('doc', lumilang.document()['id'])\n"
              "try:\n    lumilang.render({'lumilang': 1, 'id': 'bad', 'root': {'type': 'nosuchtype', 'id': 'x'}})\n"
              "except ValueError as error:\n    print('refused', error)\n"
              "print('still', lumilang.document()['id'])\n")
    _, out, _ = wire.run("s9", source)
    print(f"  s9 out: {out!r}")
    check(b"doc devdoc" in out, "lumilang.render() puts a document up and lumilang.document() reads it back")
    check(b"refused" in out and b"still devdoc" in out, "an unknown node type is a ValueError and the document stays")
    widgets = panel.tree()
    print("  tree:", next((line[:160] for line in widgets if "dev_label" in line), "(no dev_label)"))
    check(any("dev_label" in line and "from python" in line for line in widgets), "the rendered label is in the widget tree")
    again = ("document = {'lumilang': 1, 'id': 'devcount', 'root': {'type': 'label', 'id': 'dev_count', 'text': 'count {count}'}}\n"
             "lumilang.render(document, {'count': 0})\nlumilang.set(count=4)\nprint('set', lumilang.get('count'))\n"
             "lumilang.render(document, {'count': 0})\nprint('again', lumilang.get('count'))\n")
    _, out, _ = wire.run("s13", again)   # its own id: the wire drops a (sid, seq) it has seen
    check(b"set 4\n" in out and b"again 0\n" in out, f"a document rendered again reads its state, not what was set ({out!r})")
    check(any("dev_count" in line and "count 0" in line for line in panel.tree()), "and shows it in the widget tree")


def prove_i2c(panel, wire):
    # The QEMU board exposes no plugin bus: a grant's open() is NO_BUS (-2) here, a grant's addresses only glass reads.
    _, out, _ = wire.run("s10", "print('open', lumilang.i2c.open())\n", grant="i2c=0:44")
    check(b"open -2\n" in out, f"lumilang.i2c answers in a session: open() under a grant is NO_BUS on this board ({out!r})")
    _, out, _ = wire.run("s11", "print('open', lumilang.i2c.open())\n")
    check(b"open -3\n" in out, f"and with no grant in PYRUN open() is DENIED ({out!r})")
    panel.send("ALIVE")
    check(panel.wait(r"@@HERE", 10) is not None, "the panel still answers its console")


def proofs(panel, wire, question):
    prove_arming(panel, wire)
    if question:
        prove_question(panel, wire)
        return
    prove_source_and_input(wire)
    prove_json_numbers(wire)
    prove_errors(wire)
    prove_big_output(wire)
    prove_http(wire)
    prove_silence(wire)
    prove_async(wire)
    prove_secret(panel, wire)
    prove_question(panel, wire)
    prove_stop(wire)
    prove_front(panel, wire)
    prove_render(panel, wire)
    prove_i2c(panel, wire)
    print(f"  link: {len(wire.recorder.clients)} broker connections, {wire.unsent} lines found no subscriber, "
          f"{wire.duplicates} events delivered twice ({wire.recorder.redelivered} publishes flagged DUP)")
    check(not wire.conflicts, f"no seq is reused for a different event ({wire.conflicts[:1]})")
    check(wire.unsent == 0, "the panel stayed on the broker throughout")


def report_health(panel):
    panel.drain(2)
    lines = [line for line in panel.log if "I (" in line and '"heap_int"' in line]
    figures = [re.search(r'"heap":(\d+).*"heap_int":(\d+).*"heap_int_min":(\d+)', line) for line in lines]
    print(f"  RAM (heap, heap_int, heap_int_min) per health line: {[found.groups() for found in figures if found]}")
    errors = [line for line in panel.log if "Guru Meditation" in line or "abort()" in line or "Backtrace" in line]
    check(not errors, f"no panic ({errors[:2]})")
    dropped = sum("RX frame dropped" in line for line in panel.log)   # the driver's words for a full ring  # @req PLG-11
    check(not dropped, f"the emulated network card dropped no frame ({dropped} drop reports)")


def boot_and_prove(panel, recorder, question):
    check(panel.wait(r"@@READY", 300) is not None, "the PANEL_DEV_PYTHON=1 esp32s3 image boots to @@READY")
    check(not any("@@ERR dev-python" in line for line in panel.log), "dev-python comes up (PSRAM for its workers)")
    panel_id = panel_id_of(recorder, 180)
    check(panel_id is not None, f"the panel subscribes to its dn/ctrl ({panel_id})")
    if panel_id:
        wire = Wire(recorder, panel_id)
        try:
            proofs(panel, wire, question)
        finally:
            Path("/tmp/qemu_dev_python_wire.log").write_text("".join(f"{at:.3f} {way} {text}\n" for at, way, text in wire.transcript))
    report_health(panel)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--question", action="store_true", help="the network question beside a running script, alone")
    arguments = parser.parse_args()
    recorder = Recorder(BROKER_PORT)
    recorder.start()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", HTTP_PORT), Upload)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    if not arguments.no_build:
        build()
    # Real time, no -icount: with sleep=off an idle guest jumps its clock, and esp-mqtt's 1 s mid-message read times out.
    panel = Panel(merged(ROOT / "panel" / "sets" / "esp32s3" / SET / "build"), icount=None)
    try:
        boot_and_prove(panel, recorder, arguments.question)
    finally:
        panel.drain(2)
        panel.stop()
        server.shutdown()
        Path("/tmp/qemu_dev_python.log").write_text("\n".join(panel.log) + "\n")
    print(f"qemu_dev_python: {len(fails)} failed (console in /tmp/qemu_dev_python.log)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
