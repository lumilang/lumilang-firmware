#!/usr/bin/env python3
"""test_cap_python_dev - the dev Python session (docs/architecture/dev-python-session.md) on the host: the real
MicroPython built as a PANEL_DEV_PYTHON=1 image builds it (genembed.py's dev package), cap_python.c and the
python_dev_*.c files, real_cap_https.c over libcurl against a loopback HTTP server started here, the real cap_i2c
over fake_cap_i2c's mock SHT3x, cap_network's adapter over fake_cap_network, cap_ssdp's over the real cap_ssdp.c and loopback responders, the real cap_ble over fake_cap_ble's mock
radio (CAP_PYTHON_BLE, as in a set that composes it), and test_cap_python_dev.c's transport, consumer and renderer
doubles. Bounds are compiled smaller (a stall ends in 1.5 s, not 60).

A failed MicroPython check inside a held SSDP search aborts, in a process of its own (PLG-136).

The cases run one after another in one process, as a panel opens apps, in the table's order and backwards; beside them, in
processes and with servers of their own, what reads a log, ends the process or draws.

Then the mutation checks: each gate (arming, the sha256 check, the stdin window) broken in a copy of the source, and
the cases that guard it must fail; a mutant that passes is a gate no test holds. The same for a Response cut short by a
later request(), which must raise rather than end clean (#3317).

    python3 plugin/test/test_cap_python_dev.py [--no-mutants] [case ...]

A network-granted app (PLG-124) runs on the same worker: the `app` case (test_sonos_app.py builds the session as an
image without PANEL_DEV_PYTHON does). The `app_render` case is an installed app over the real renderer, as the Android
app builds it (APP-21).

Needs libcurl's headers (libcurl4-openssl-dev). UBSan only. @req DEV-49 @req PLG-124 @req APP-21
"""
import concurrent.futures
import functools
import hashlib
import http.server
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CAPS = ROOT / "plugin" / "caps"
CAP = CAPS / "cap_python"
HOST = ROOT / "plugin" / "host"

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_cap_python import (SESSION_WRAPS, STOP_LINK, aborted_in_assert, compile_and_link as link_python,  # noqa: E402
                             harness, run_without_core, sanitize, stop_flags, third_party)

BIG = 5 * 1024 * 1024
BEARER = "tok-SECRET-1"
BOUNDS = ["-DPYTHON_DEV_TEST_BOUNDS=1", "-DPYTHON_DEV_STALL_NOTE_MS=300u", "-DPYTHON_DEV_STALL_END_MS=1500u",
          "-DPYTHON_DEV_CALL_MS=800u", "-DPYTHON_DEV_CPU_MS=1500u", "-DPYTHON_APP_CALL_CPU_MS=600u"]

# The gates, each broken one way, and the cases that must notice.
MUTANTS = [
    ("arming", "python_dev_session.c", "if (!cap_python_dev_armed()) {", "if (false) {", ["unarmed"]),
    ("sha256", "python_dev_session.c", "whole && !memcmp(digest, session.sha, sizeof digest)", "whole", ["sha"]),
    ("window", "python_dev_session.c", "offset >= session.in_said + CAP_PYTHON_DEV_WINDOW * CAP_PYTHON_DEV_CHUNK_BYTES",
     "false", ["window"]),
    ("grant", "cap_python.c", "return !memcmp(digest, s_network_digest, sizeof digest);", "return true;", ["app"]),
    ("secret_of_the_run", "python_dev_session.c", "memcpy(session.app_owner, s_lent_owner, sizeof session.app_owner);", "", ["secret"]),
    ("cut_short", "python_dev_http.c", "job->result = job->cut_short ? ESP_FAIL : result;", "job->result = result;",
     ["http_later", "http_example"]),
    ("halves", "python_dev_async.c", "    if (name != MP_QSTR_asyncio && name", "    if (name == MP_QSTR__panel) return MP_OBJ_FROM_PTR(&panel_module);\n    if (name != MP_QSTR_asyncio && name",
     ["async_guards"]),
    ("overrun", "python_dev_async.c", "    python_dev_call_begin(true);\n", "", ["async"]),
    ("handed", "python_dev_async.c", """    mp_obj_t moved = MP_STATE_VM(lumilang_moved);
    if (moved == MP_OBJ_NULL) return MP_OBJ_STOP_ITERATION;
    ((mp_obj_tuple_t *) MP_OBJ_TO_PTR(poll->pair))->items[0] = moved;   /* first: a collection may run in the next call */
    MP_STATE_VM(lumilang_moved) = python_waits_serve();
""", """    static mp_obj_t s_unseen;   /* where no collection looks */
    mp_obj_t moved = MP_STATE_VM(lumilang_moved) ? MP_STATE_VM(lumilang_moved) : s_unseen;
    MP_STATE_VM(lumilang_moved) = s_unseen = MP_OBJ_NULL;
    if (moved == MP_OBJ_NULL) return MP_OBJ_STOP_ITERATION;
    ((mp_obj_tuple_t *) MP_OBJ_TO_PTR(poll->pair))->items[0] = moved;
    s_unseen = python_waits_serve();
""", ["async_handed"]),
    ("still", "python_dev_http.c", "if (!stands_still(job, bound, full && next)) continue;", "if (!stands_still(job, bound, full && next) || true) continue;", ["async"]),
    ("dropped", "python_dev_http.c", "now | 1u;\n    gc_collect();\n", "now | 1u;\n", ["async"]),
    ("own_answer", "python_dev_http.c", "if (own) answer_close", "if (own || answer) answer_close", ["async"]),
    ("plain_generator", "python_dev_async.c", "bool coroutine = s_async && ", "bool coroutine = ", ["async"]),
    ("bare_yield", "python_dev_async.c", " || !waits(task, mark)", " || (false && !waits(task, mark))", ["async"]),
    ("worker_watch", "python_dev_session.c", "bool stuck = quiet >= WATCH_ROUNDS;", "bool stuck = false;", ["runs_on_app"]),
]
STATES = 20000   # the cut-short cases' first answer: past the 4 KB ring, so a later request() ends it
FIXED = {"/latin": (b"", "text/plain; name=Z\xf6ne"),   # a Latin-1 header, as an older device sends one
         "/pulls.json": (b'{"total_count": 2, "items": [{"id": 1, "title": "one", "user": {"login": "a"}, "labels": [{"name": "x"}, {"name": "y"}]}, '
                         b'{"title": "two", "labels": [], "id": 2}]}', "application/json"),   # @req PLG-193
         "/title.json": (b'{"items": [{"id": 1, "title": "' + b"x" * 20000 + b'"}]}', "application/json"),
         "/labels.json": (b'{"items": [{"id": 1, "labels": [' + b", ".join([b'{"name": "n"}'] * 2000) + b"]}]}", "application/json"),
         "/bent.json": (b'{"items": [{"id": 1}, {"id": 2}, {"id": 3,}]}', "application/json"),
         "/api/config": (b'{"version": 1}', "application/json")}
BROKEN = {"/short": (STATES, 0), "/cut/": (2000, 0), "/stall/": (2000, 1.5)}   # /stall/: longer than the call bound
COMPONENTS = ROOT / "panel" / "components"
FIXTURES = ROOT / "plugin" / "host" / "fixtures" / "sonos-remote"
BIG_JSON_ITEMS = 60000
BUILT = "CAP_PYTHON_DEV_BUILT"
EXAMPLE_ENVIRONMENT = dict(os.environ, EXAMPLE_DOC=str(ROOT / "docs" / "architecture" / "calling-capabilities.md"))   # its examples run as written


def big_byte(index: int) -> int:
    return (index * 31 + 7) & 0xFF


class Server(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    seen: list = []
    held = most = 0   # /after/ requests being answered, and the most at once

    def log_message(self, *args):   # quiet
        pass

    def reply(self, status: int, body: bytes, kind="text/plain"):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def chunked(self):
        slow = self.path.startswith("/slow/")   # a slow runner: the first piece arrives alone, the rest 0.3 s later
        if self.path == "/big.json":
            items = (b'{"id": %d, "name": "item %d"}' % (number, number) for number in range(BIG_JSON_ITEMS))
            pieces = [b'{"items": [', *(b"," + item if number else item for number, item in enumerate(items)),
                      b'], "count": %d, "ok": true}' % BIG_JSON_ITEMS]
        else:
            body = (FIXTURES / self.path.split("/", 2)[2]).read_bytes()
            pieces = [body[start:start + 50] for start in range(0, len(body), 50)]
        self.send_response(200)
        self.send_header("Content-Type", "application/json" if self.path == "/big.json" else "text/xml")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        for number, piece in enumerate(pieces):
            self.wfile.write(b"%x\r\n" % len(piece) + piece + b"\r\n")
            if slow and number == 0:
                time.sleep(0.3)
        self.wfile.write(b"0\r\n\r\n")
        return None

    def big(self):
        if self.headers.get("Authorization") != f"Bearer {BEARER}" or self.headers.get("X-Probe") != "dev-48":
            return self.reply(401, b"no")
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(BIG))
        self.end_headers()
        pattern = bytes(big_byte(index) for index in range(256))
        for _ in range(BIG // 256):   # 31 * 256 == 0 mod 256: every 256-byte block is the same
            self.wfile.write(pattern)
        return None

    def do_GET(self):
        self.seen.append((self.command, self.path, dict(self.headers)))
        if self.path.startswith(("/fixture/", "/slow/")) or self.path == "/big.json":   # PLG-121: chunked, as a Sonos answers
            return self.chunked()
        if self.path == "/big":
            return self.big()
        if self.path in ("/echo", "/orders"):
            return self.reply(200, self.told().encode())
        if self.path == "/api/states":
            return self.reply(200, bytes(big_byte(index) for index in range(STATES)), "application/json")
        if self.path in FIXED:
            return self.reply(200, *FIXED[self.path])
        if self.path.startswith("/after/"):   # PLG-191
            return self.after(*self.path.split("/")[2:])
        if self.path in BROKEN:
            return self.broken(*BROKEN[self.path])
        if self.path == "/slow":   # headers past the test's 800 ms per-call bound
            time.sleep(1.2)
            return self.reply(200, b"late")
        if self.path == "/basic":
            ok = self.headers.get("Authorization") == "Basic dXNlcjpwdy1TRUNSRVQtMg=="   # user:pw-SECRET-2
            return self.reply(200 if ok else 401, b"basic ok" if ok else b"no")
        return self.reply(404, b"none")

    def told(self) -> str:
        """What a header held, for the script to compare; or how often /order was asked for."""
        return self.headers.get("X-Key") or "" if self.path == "/echo" else str(sum(path == "/order" for _, path, _ in self.seen))

    def after(self, wait: str, text: str):
        """`text` after `wait` ms; how many were asked for at once is counted."""
        type(self).held += 1
        type(self).most = max(type(self).most, type(self).held)
        time.sleep(int(wait) / 1000)
        type(self).held -= 1
        self.reply(200, text.encode())

    def broken(self, declared: int, stalls: float):
        """1000 bytes of the `declared`, then nothing for `stalls` s, then the end."""
        self.send_response(200)
        self.send_header("Content-Length", str(declared))
        self.end_headers()
        self.wfile.write(bytes(1000))
        time.sleep(stalls)
        self.close_connection = True

    def do_PUT(self):
        self.seen.append((self.command, self.path, dict(self.headers)))
        digest = hashlib.sha256()
        size = 0
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            while True:
                length = int(self.rfile.readline().split(b";")[0], 16)
                if not length:
                    self.rfile.readline()
                    break
                block = self.rfile.read(length)
                digest.update(block)
                size += len(block)
                self.rfile.readline()
        else:
            left = int(self.headers.get("Content-Length", "0"))
            while left:
                block = self.rfile.read(min(left, 65536))
                digest.update(block)
                size += len(block)
                left -= len(block)
        ok = self.headers.get("Authorization") == "Basic dTpw" and self.headers.get("X-Probe") == "dev-48"
        self.reply(200 if ok else 401, f"{size} {digest.hexdigest()}".encode() if ok else b"no")


class Quiet(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):   # a client closing a 5 MB answer early is a case, not a fault
        pass


def serve() -> tuple:
    """A server for one run alone, since it counts what it was asked: its class and its port."""
    own = type("Own", (Server,), {"seen": [], "held": 0, "most": 0})
    server = Quiet(("127.0.0.1", 0), own)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return own, str(server.server_address[1])


SSDP_ZONE_PLAYER = "urn:schemas-upnp-org:device:ZonePlayer:1"
SSDP_TARGET: list = []   # cap_ssdp's group and port, moved onto the loopback responders by start_ssdp_responders()


def start_ssdp_responders() -> None:
    """Two Sonos-shaped responders, each its own source, answering a ZonePlayer M-SEARCH and nothing else."""
    listener = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    listener.bind(("127.0.0.1", 0))
    second = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    second.bind(("127.0.0.1", 0))
    third = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)   # a USN in Latin-1, not UTF-8
    third.bind(("127.0.0.1", 0))

    def reply(room: str, port: int) -> bytes:
        return (f"HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age = 1800\r\nEXT:\r\n"
                f"LOCATION: http://127.0.0.1:{port}/xml/device_description.xml\r\nST: {SSDP_ZONE_PLAYER}\r\n"
                + (f"USN: uuid:RINCON_{room}::{SSDP_ZONE_PLAYER}\r\n" if room else "") + "\r\n").encode("latin-1")

    crowd = [socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(32)]   # with `second`, one past the bound
    for member in crowd:
        member.bind(("127.0.0.1", 0))

    def answer():
        while True:
            datagram, sender = listener.recvfrom(2048)
            if f"ST: {SSDP_ZONE_PLAYER}".encode() in datagram:
                listener.sendto(reply("KITCHEN", 1400), sender)
                second.sendto(reply("", 1401), sender)
                third.sendto(reply("K\xdcCHE", 1402), sender)
            elif b"ST: ssdp:all" in datagram:
                for port, member in enumerate([second, *crowd], start=2000):
                    member.sendto(reply("", port), sender)

    threading.Thread(target=answer, daemon=True).start()
    SSDP_TARGET[:] = ['-DCAP_SSDP_ADDR="127.0.0.1"', f"-DCAP_SSDP_PORT={listener.getsockname()[1]}"]


@functools.cache
def dev_package(variable="PANEL_DEV_PYTHON") -> Path | None:
    env = dict(os.environ, **{variable: "1"})
    made = subprocess.run([sys.executable, str(CAP / "genembed.py")], capture_output=True, text=True, env=env)
    if made.returncode:
        print(f"test_cap_python_dev: no dev embed package: {made.stderr.strip()}", file=sys.stderr)
        return None
    return Path(made.stdout.strip())


def compile_and_link(out: Path, ours: list, theirs: list, includes: list, name: str, defines=(), libraries=(), link=()) -> Path | None:
    package = dev_package()
    if not package:
        return None
    flags = ["-std=gnu99", "-O1", "-g", "-pthread", "-DPANEL_PYTHON=1", "-DPANEL_DEV_PYTHON=1", "-DCAP_PYTHON_BLE=1",
             *BOUNDS, *SSDP_TARGET, *defines, *stop_flags(package),
             *sanitize(), *[f"-I{include}" for include in includes]]
    return link_python(out, ours, theirs, flags, name, link=["-pthread", SESSION_WRAPS, *STOP_LINK, *link],
                       libs=[*libraries, "-lcurl", "-lm"],
                       threads=min(4, os.cpu_count() or 4))


def session_sources(swap=None) -> list:
    """The dev session as a PANEL_DEV_PYTHON=1 image compiles it, and what it reaches on the host."""
    ours = [CAP / name for name in ("cap_python.c", "python_vm.c", "python_dev_session.c", "python_dev_vm.c",
                                    "python_dev_http.c", "python_json.c", "python_math.c", "python_dev_codec.c",
                                    "python_dev_stream.c", "python_dev_filter.c", "python_dev_async.c", "python_dev_time.c", "python_dev_store.c", "python_dev_text.c")]
    ours = [(swap or {}).get(source.name, source) for source in ours]
    return ours + [CAPS / "cap_i2c" / "cap_i2c_python.c", CAPS / "cap_i2c" / "cap_i2c.c", HOST / "fakes" / "fake_cap_i2c.c",
                   CAPS / "cap_network" / "cap_network_python.c", HOST / "fakes" / "fake_cap_network.c",
                   CAPS / "cap_ssdp" / "cap_ssdp_python.c", CAPS / "cap_ssdp" / "cap_ssdp.c", HOST / "fakes" / "fake_wall_clock.c",
                   CAPS / "cap_time" / "cap_time.c", HOST / "fakes" / "fake_cap_time.c", CAPS / "cap_secret" / "cap_secret.c", HOST / "fakes" / "fake_cap_keep.c",
                   CAPS / "cap_ble" / "cap_ble_python.c", CAPS / "cap_ble" / "cap_ble.c", HOST / "fakes" / "fake_cap_ble.c",
                   HOST / "real" / "real_cap_https.c", HOST / "fakes" / "fake_cap_tcp.c",
                   COMPONENTS / "json_stream" / "json_stream.c", harness.lwjson_source(), COMPONENTS / "xml_stream" / "xml_stream.c"]


def secret_includes() -> list:
    return [CAPS / "cap_secret" / "include", CAPS / "cap_keep" / "include", CAPS / "cap_time" / "include"]


def stream_includes() -> list:
    """json_stream's and xml_stream's headers and the trees they compile in (lwjson, yxml), at their pins (REG-7)."""
    sys.path.insert(0, str(ROOT / "tools"))
    import fetchdep
    return [COMPONENTS / "json_stream" / "include", harness.lwjson_dir(),
            COMPONENTS / "xml_stream" / "include", fetchdep.source_dir(COMPONENTS / "xml_stream/deps/yxml.json")]


def renderer_parts(package: Path) -> tuple:
    """The records build of lumilang.c over the real host LVGL (lumilang_cc.py's records set): its sources, include
    directories, defines and libraries."""
    sys.path.insert(0, str(ROOT / "panel" / "test"))
    import lumilang_cc
    engine = [source for source in lumilang_cc.sources("unused.c", records=True)[1:] if source != harness.lwjson_source()]   # session_sources() links it
    includes = [*(path for path in lumilang_cc.INCLUDES if path.name != "lvmock"), harness.lwjson_dir(), harness.mdi_dir(),
                ROOT / "panel" / "test", CAP / "port", package, CAP / "include", CAP, CAPS / "cap_i2c" / "include",
                CAPS / "cap_https" / "include", CAPS / "cap_tcp" / "include", CAPS / "cap_network" / "include",
                CAPS / "cap_ble" / "include", CAPS / "cap_ssdp" / "include", *secret_includes(), HOST / "fakes", CAPS / "cap_control" / "include",
                ROOT / "plugin/plugins/mqtt-link/include", *stream_includes()]
    library = harness.build_lvgl(quiet=True)
    # LUMILANG_TEST_HOOKS: lumilang_records_rig.c links lumilang_frames_asked_debug(), which lumilang.c defines only with it.
    return (engine, includes, ("-DLUMILANG_RECORDS=1", "-DLUMILANG_TEST_HOOKS=1", *harness.lv_flags()),
            (str(library), f"-Wl,-rpath,{library.parent}"))


def build_render(out: Path) -> Path | None:
    """test_cap_python_dev_render.c: a dev session over the real renderer, with the plugin runtime and dev-python as a
    panel links them."""
    package = dev_package()
    if not package:
        return None
    engine, includes, defines, libraries = renderer_parts(package)
    ours = session_sources() + [ROOT / "plugin/test/test_cap_python_dev_render.c", COMPONENTS / "plug" / "plug.c",
                                ROOT / "plugin/plugins/dev-python/dev_python.c"]
    return compile_and_link(out, ours, engine + third_party(package), includes, "test_cap_python_dev_render",
                            defines=defines, libraries=libraries)


def build_app_render(out: Path) -> Path | None:
    """test_cap_python_app_render.c: an installed app over the real renderer, as the Android app builds it: no
    PANEL_DEV_PYTHON, so no I2C or BLE adapter, and PANEL_PYTHON_SESSION. @req APP-21"""
    package = dev_package("CAP_PYTHON_SESSION")
    if not package:
        return None
    engine, includes, defines, libraries = renderer_parts(package)
    ours = [source for source in session_sources() if "ble" not in source.name and "i2c" not in source.name] \
        + [ROOT / "plugin/test/test_cap_python_app_render.c"]
    flags = ["-std=gnu99", "-O1", "-g", "-pthread", "-DPANEL_PYTHON=1", "-DCAP_PYTHON_SESSION=1", "-DPANEL_PYTHON_SESSION=1",
             *SSDP_TARGET, *defines, *stop_flags(package), *sanitize(), *[f"-I{include}" for include in includes]]
    return link_python(out, ours, engine + third_party(package), flags, "test_cap_python_app_render",
                       link=["-pthread", SESSION_WRAPS, *STOP_LINK], libs=[*libraries, "-lcurl", "-lm"],
                       threads=min(4, os.cpu_count() or 4))


def build(out: Path, swap: dict | None = None) -> Path | None:
    if not swap and os.environ.get(BUILT):   # a test this one starts: the same build, made already
        return Path(os.environ[BUILT])
    package = dev_package()
    if not package:
        return None
    includes = [CAP / "port", package, CAP / "include", CAP, CAPS / "cap_i2c" / "include", CAPS / "cap_https" / "include",
                CAPS / "cap_tcp" / "include", CAPS / "cap_network" / "include", CAPS / "cap_ble" / "include", CAPS / "cap_ssdp" / "include", *secret_includes(), HOST / "fakes", HOST / "shim", ROOT / "plugin" / "test", ROOT / "lumilang" / "engine", ROOT / "lumilang" / "include", *stream_includes()]
    ours = session_sources(swap) + [*harness.NUMBER_HOST, ROOT / "plugin/test/test_cap_python_dev.c"]
    # The PLG-136 cases count the session's PSRAM blocks and fail a MicroPython check inside lumilang.render() and ssdp.search().
    return compile_and_link(out, ours, third_party(package), includes, "test_cap_python_dev",
                            link=["-Wl,--wrap=python_dev_alloc,--wrap=python_dev_free,--wrap=python_json_write",
                                  "-Wl,--wrap=cap_ssdp_search,--wrap=mp_init"])


def app_prints_to_the_log(own, log: str) -> str:
    """PLG-124: an app's print() is a `pyapp:` log line, not a dev event."""
    return "" if "pyapp: fetched ['PLAYING']" in log else "the app's print() is not in the log"


def tasks_report(own, log: str) -> str:
    """PLG-191: a task's exception is in the log whole, the line that names it led by the app; the requests went one at a time."""
    wanted = ['pyapp:   File "script", line 10, in deep', 'the app: on("bad"), line 10: ValueError: lost?',
              "RuntimeError: ran 0 s without an await; that task ended, the app goes on"]
    missing = [text for text in wanted if text not in log]
    return f"missing in the log {missing}, {own.most} requests at once" if missing or own.most > 1 else ""


def line_bounds_agree() -> bool:
    """mqtt-link's dev-image line bound is the session's longest line (it cannot include the dev header)."""
    header = (CAP / "include" / "cap_python_dev.h").read_text()
    link = (ROOT / "plugin/plugins/mqtt-link/mqtt_link.c").read_text()
    ours = re.search(r"#define CAP_PYTHON_DEV_LINE_MAX\s+(\d+)u", header)
    theirs = re.search(r"#if PANEL_DEV_PYTHON && !defined\(MQTT_LINK_LINE_MAX\)[^#]*#define MQTT_LINK_LINE_MAX (\d+)", link)
    agree = bool(ours and theirs and ours.group(1) == theirs.group(1))
    print(f"  {'ok  ' if agree else 'FAIL'}  mqtt-link's dev line bound is CAP_PYTHON_DEV_LINE_MAX")
    return agree


def build_gate_holds() -> bool:
    """plugc composes dev-python only for PANEL_DEV_PYTHON=1 on a PSRAM tier, and never beside a signing key."""
    sys.path.insert(0, str(ROOT / "plugin"))
    import contextlib
    import io
    import plugc
    def composed(target, env):
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                return "dev-python" in plugc.resolve_for_target(["launcher"], target, env)["plugins"]
        except plugc.Refused:
            return None
    outcomes = {
        "unset: not composed": composed("esp32s3", {}) is False,
        "PANEL_DEV_PYTHON=1 on a PSRAM target: composed": composed("esp32s3", {"PANEL_DEV_PYTHON": "1"}) is True,
        "beside PANEL_OTA_KEY: refused": composed("esp32s3", {"PANEL_DEV_PYTHON": "1", plugc.SIGN_ENV: "key"}) is None,
        "on a no-PSRAM target: refused": composed("esp32c3", {"PANEL_DEV_PYTHON": "1"}) is None,
    }
    for what, held in outcomes.items():
        print(f"  {'ok  ' if held else 'FAIL'}  build gate: {what}")
    return all(outcomes.values())


def server_saw_login(own, log: str) -> str:
    """The server's side of it: what it was sent, read where the panel cannot lie about it."""
    gets = [headers for command, path, headers in own.seen if path == "/big"]
    if gets and gets[0].get("Authorization") == f"Bearer {BEARER}" and gets[0].get("X-Probe") == "dev-48":
        return ""
    return "the server did not see the bearer and X-Probe on /big"


def backwards() -> list:
    """test_cap_python_dev.c's cases from the last to the first, but those of a panel not armed yet, which no later case can make."""
    table = Path(__file__).with_suffix(".c").read_text().partition("static const case_t CASES[] = {")[2].partition("};")[0]
    names = re.findall(r'\{"(\w+)", case_\w+\}', table)
    return names[:2] + names[:1:-1]


def cases_pass(binary: Path, cases: list, read_after=None) -> str:
    """`cases`, or all, one after another in a process and with a server of its own; what went wrong."""
    own, port = serve()
    run = subprocess.run([str(binary), port, *cases], capture_output=True, text=True, errors="replace", env=EXAMPLE_ENVIRONMENT)
    if run.returncode:
        return f"exit {run.returncode}\n{run.stdout}\n{run.stderr[-6000:]}"
    return read_after(own, run.stderr) if read_after else ""


def held_search_aborts(binary: Path) -> str:
    """A failed check while the SSDP search holds its region aborts, in a process of its own. @req PLG-136"""
    run = run_without_core([str(binary), serve()[1], "ssdp_held"], binary.parent)
    return "" if aborted_in_assert(run, "micropython-py-") else f"exit {run.returncode}\n{run.stdout[-600:]}\n{run.stderr[-600:]}"


def runs_on_ends(binary: Path, where: str) -> str:
    """A script that no longer answers, on the session's worker: a process each, since no script runs after it. @req PLG-203"""
    run = subprocess.run([str(binary), serve()[1], f"runs_on_{where}"], capture_output=True, text=True, timeout=60)
    return f"exit {run.returncode}\n{run.stdout[-900:]}\n{run.stderr[-600:]}" if run.returncode else ""


def draws(out: Path, build_it) -> str:
    """A build over the real renderer, and its run."""
    out.mkdir()
    drawn = build_it(out)
    if not drawn:
        return "no build"
    run = subprocess.run([str(drawn)], capture_output=True, text=True, errors="replace")
    return f"exit {run.returncode}\n{run.stdout}\n{run.stderr[-6000:]}" if run.returncode else ""


def mutant_caught(out: Path, file: str, before: str, after: str, guards: list) -> str:
    text = (CAP / file).read_text()
    if text.count(before) != 1:
        return f"the gate '{before}' is not once in {file}"
    out.mkdir()
    (out / file).write_text(text.replace(before, after, 1))
    mutant = build(out, {file: out / file})
    if not mutant:
        return "no build"
    run = subprocess.run([str(mutant), serve()[1], *guards], capture_output=True, text=True, errors="replace",
                         env=dict(EXAMPLE_ENVIRONMENT, FIRST_FAILURE_ENDS="1"))
    noticed = [line.strip() for line in run.stdout.splitlines() if line.startswith("  FAIL")]
    print(f"        {out.name}: {noticed[0][:160] if noticed else f'exit {run.returncode}'}")
    return "" if run.returncode else f"survived {', '.join(guards)}"


def another_test(name: str, binary: Path) -> str:
    """A test beside this one that drives the same build; it gets the binary."""
    run = subprocess.run([sys.executable, str(Path(__file__).with_name(name))], capture_output=True, text=True, env=dict(os.environ, **{BUILT: str(binary)}))
    return f"exit {run.returncode}\n{run.stdout}\n{run.stderr[-6000:]}" if run.returncode else ""


# A job is (what, its function, its arguments). Each works in processes of its own, so they run side by side.
READ_AFTER = {"async": tasks_report, "app": app_prints_to_the_log, "http": server_saw_login}
DRAWN = {"render_real": build_render, "app_render": build_app_render}


def alone(binary: Path, case: str) -> tuple:
    return f"the case {case} and what is read after it", cases_pass, (binary, [case], READ_AFTER[case])


def jobs_runs_on(binary: Path) -> list:
    return [(f"a script that no longer answers: {where}", runs_on_ends, (binary, where)) for where in ("app", "left", "session")]


def jobs_drawn(out: Path, cases) -> list:
    harness.build_lvgl(quiet=True)   # once, before those that link it
    return [(case, draws, (out / case, DRAWN[case])) for case in cases]


def jobs_named(out: Path, binary: Path, cases: list) -> list:
    """Those of the command line: what the table holds in one process, in the order given."""
    drawn = [case for case in cases if case in DRAWN]
    in_table = [case for case in cases if case not in DRAWN and case != "runs_on"]
    jobs = [alone(binary, case) for case in cases if case in READ_AFTER]
    if in_table:
        jobs.append((", ".join(in_table), cases_pass, (binary, in_table)))
    if "runs_on" in cases:
        jobs += jobs_runs_on(binary)
    return jobs + (jobs_drawn(out, drawn) if drawn else [])


def jobs_mutants(out: Path) -> list:
    return [(f"mutant {name}: caught by {', '.join(guards)}", mutant_caught, (out / f"mutant_{name}", file, before, after, guards))
            for name, file, before, after, guards in MUTANTS]


def jobs_all(out: Path, binary: Path, mutants: bool) -> list:
    # A panel opens one app after another: what one case leaves must not hurt the next, whichever it is.
    jobs = [alone(binary, "async"), alone(binary, "app"),
            ("every case, one after another", cases_pass, (binary, [], server_saw_login)),
            ("every case, the last one first", cases_pass, (binary, backwards())),
            ("a failed check in a held SSDP search aborts", held_search_aborts, (binary,)),
            *jobs_runs_on(binary), *jobs_drawn(out, DRAWN), *(jobs_mutants(out) if mutants else []),
            # asyncio: the files of the pinned release, and MicroPython's own programs for them. @req PLG-135 @req PLG-202
            ("MicroPython's own asyncio", another_test, ("test_cap_python_asyncio.py", binary)),
            # the version an app may rely on, and the parts written over the session. @req PLG-209 @req PLG-202
            ("the names are those names.json promises", another_test, ("test_python_names.py", binary)),
            ("what an app's script needs", another_test, ("test_python_needs.py", binary)),
            ("the Python parts", another_test, ("test_python_parts.py", binary)),
            ("the examples of docs/python", another_test, ("test_python_guide.py", binary))]   # @req PLG-171
    if shutil.which("jq") or os.environ.get("CI"):   # the CI image has jq
        return [*jobs, ("the filters are jq's", another_test, ("test_cap_python_filter.py", binary))]
    print("SKIPPED: the filters against jq (PLG-193), this machine has no jq: apt-get install -y jq")
    return jobs


def timed(check, *arguments) -> tuple:
    began = time.monotonic()
    return check(*arguments), time.monotonic() - began


def main() -> int:
    args = sys.argv[1:]
    if not line_bounds_agree() or not build_gate_holds():
        return 1
    start_ssdp_responders()
    cases = [arg for arg in args if not arg.startswith("--")]
    failed = 0
    with tempfile.TemporaryDirectory() as folder, concurrent.futures.ThreadPoolExecutor(harness.JOBS) as pool:
        out = Path(folder)
        binary = build(out)
        if not binary:
            return 1
        jobs = jobs_named(out, binary, cases) if cases else jobs_all(out, binary, "--no-mutants" not in args)
        running = {pool.submit(timed, check, *arguments): what for what, check, arguments in jobs}
        for done in concurrent.futures.as_completed(running):
            wrong, seconds = done.result()
            failed += bool(wrong)
            print(f"  {'FAIL' if wrong else 'ok  '}  {running[done]} ({seconds:.1f} s){': ' + wrong if wrong else ''}", flush=True)
    print(f"test_cap_python_dev: {len(running)} jobs, {failed} failed")
    return 1 if failed else 0

if __name__ == "__main__":
    sys.exit(main())
