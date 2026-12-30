#!/usr/bin/env python3
"""test_sonos_app - plugin/plugins/sonos-app against mock_sonos.py on the host (PLG-125), on the session as a shipped
image builds it (PLG-124: CAP_PYTHON_SESSION, no PANEL_DEV_PYTHON): the real MicroPython, cap_python and python_dev_*.c,
real_cap_https.c over libcurl and the real cap_ssdp.c aimed at the mock's SSDP port. Two zones, Muster and Testzimmer;
test_sonos_app.c taps play, next, a volume release and a room tile, and this side asks the mock what each did. Then
the mock goes away (offline, the app keeps running, a tap is refused) and comes back (the app finds it again). Last, the
app is closed and opened five times: after each close the session's allocations and tasks are back where they were
before the first open. No line the app printed holds a room name, a title or an address.

    python3 plugin/test/test_sonos_app.py

Needs libcurl's headers (libcurl4-openssl-dev). @req PLG-124 @req PLG-125
"""
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import time
import types
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import mock_sonos  # noqa: E402
import test_cap_python_dev as dev  # noqa: E402
from test_cap_python import MICROPYTHON_WRAPS, STOP_LINK, compile_and_link, sanitize, stop_flags, third_party  # noqa: E402

APP = ROOT / "plugin" / "plugins" / "sonos-app" / "sonos_app.py"
ROOMS = ("Muster", "Testzimmer")   # test_sonos_app.c and the printed lengths count on these
RENDERING = ("/MediaRenderer/RenderingControl/Control", "urn:schemas-upnp-org:service:RenderingControl:1")
AV_TRANSPORT = ("/MediaRenderer/AVTransport/Control", "urn:schemas-upnp-org:service:AVTransport:1")   # namecheck: ok UPnP's service name, AVTransport
failures = []


def check(what, held, detail=""):
    print(f"  {'ok  ' if held else 'FAIL'}  {what}{'' if held else f' ({detail})'}")
    if not held:
        failures.append(what)


def free_port(kind=socket.SOCK_STREAM) -> int:
    with socket.socket(socket.AF_INET, kind) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def soap(port, service, action, name, arguments=""):
    """One SOAP call of our own to the mock: what it holds now, read where the panel cannot lie about it."""
    path, service_type = service
    body = (f'<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body>'
            f'<u:{action} xmlns:u="{service_type}"><InstanceID>0</InstanceID>{arguments}</u:{action}></s:Body></s:Envelope>')
    request = urllib.request.Request(f"http://127.0.0.1:{port}{path}", body.encode(), method="POST",
                                     headers={"Content-Type": 'text/xml; charset="utf-8"', "SOAPACTION": f'"{service_type}#{action}"'})
    with urllib.request.urlopen(request, timeout=3) as reply:
        found = re.search(f"<{name}>([^<]*)</{name}>", reply.read().decode())
    return found.group(1) if found else ""


def eventually(read, wanted, seconds=4.0):
    """`read()` until it answers `wanted`: the app's call follows the tap's own local write."""
    for _ in range(int(seconds * 20)):
        if read() == wanted:
            return True
        time.sleep(0.05)
    return False


def mock(ports, ssdp_port):
    zones = ",".join(f"{room}:{port}" for room, port in zip(ROOMS, ports))
    started = subprocess.Popen([sys.executable, str(HERE / "mock_sonos.py"), "--zones", zones, "--ip", "127.0.0.1",
                                "--ssdp-drop", "0", "--ssdp-port", str(ssdp_port), "--quiet"],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        try:
            soap(ports[0], RENDERING, "GetVolume", "CurrentVolume", "<Channel>Master</Channel>")
            return started
        except OSError:
            time.sleep(0.05)
    started.kill()
    raise SystemExit("test_sonos_app: the mock did not come up")


def build(out: Path, ssdp_port: int) -> Path | None:
    package = dev.dev_package("CAP_PYTHON_SESSION")
    if not package:
        return None
    # A shipped session reaches no I2C or BLE: only a dev session takes their grants (PLG-124).
    ours = [source for source in dev.session_sources() if "ble" not in source.name and "i2c" not in source.name] \
        + [*dev.harness.NUMBER_HOST, HERE / "test_sonos_app.c"]
    includes = [dev.CAP / "port", package, dev.CAP / "include", dev.CAP, *(dev.CAPS / cap / "include" for cap in
                ("cap_i2c", "cap_https", "cap_tcp", "cap_network", "cap_ssdp", "cap_secret", "cap_keep", "cap_time")), dev.HOST / "fakes", dev.HOST / "shim",
                dev.ROOT / "lumilang" / "engine", dev.ROOT / "lumilang" / "include", *dev.stream_includes()]
    flags = ["-std=gnu99", "-O1", "-g", "-pthread", "-DPANEL_PYTHON=1", "-DCAP_PYTHON_SESSION=1", '-DCAP_SSDP_ADDR="127.0.0.1"',
             f"-DCAP_SSDP_PORT={ssdp_port}", *sanitize(), *stop_flags(package), *[f"-I{include}" for include in includes]]
    return compile_and_link(out, ours, third_party(package), flags, "test_sonos_app", link=["-pthread", MICROPYTHON_WRAPS, *STOP_LINK],
                            libs=["-lcurl", "-lm"], threads=min(4, os.cpu_count() or 4))


def shipped_has_no_dev_protocol(binary: Path) -> None:
    """PLG-124: the session as a shipped image builds it has the app's entries and none of the PY* protocol's."""
    listed = subprocess.run(["nm", "--defined-only", str(binary)], capture_output=True, text=True)
    defined = listed.stdout
    check("the shipped session links the app's entries and no PY* line, arming or I2C", listed.returncode == 0
          and "python_app_start" in defined and "cap_python_lend_network" in defined
          and "cap_python_dev_line" not in defined and "cap_python_dev_arm" not in defined
          and "cap_i2c_python_grant" not in defined)


def judge(name, held, keys, line, ports):
    """What one step of test_sonos_app.c must have done, read off its keys and the mock."""
    if name == "closed":
        check("each close gives back every byte and task the app took (its census is the line above)", held == "ok", line)
        return
    check(f"step {name}: the screen answered", held == "ok", line)
    if name == "found":
        check("both rooms, the first by name shown first",
              keys.get("n") == "2" and keys.get("r1") == f'"{min(ROOMS)}"' and keys.get("sel") == "1", line)
        check("with its title, artist, album and volume", keys.get("vol") == "23" and [json.loads(keys.get(name, '""')) for name in ("track", "artist", "album")]
              == list(mock_sonos.SOURCES["spotify"]["tracks"][0][:3]), line)
        check("a board with no picture calls keeps the drawn sleeve: no picture node, no cover", keys.get("picture") == "0" and keys.get("has_art") == "0", line)
    elif name == "play":
        check("play sent Pause to Muster", eventually(lambda: soap(ports[0], AV_TRANSPORT, "GetTransportInfo",
                                                                  "CurrentTransportState"), "PAUSED_PLAYBACK"))
    elif name == "next":
        check("a title with an apostrophe, an ampersand, umlauts and an en dash, escaped twice on the wire, reads as written",
              json.loads(keys.get("track", '""')) == mock_sonos.SOURCES["spotify"]["tracks"][1][0], line)
    elif name == "volume":
        check("a volume release set Muster to 40", eventually(lambda: soap(ports[0], RENDERING, "GetVolume", "CurrentVolume",
                                                                         "<Channel>Master</Channel>"), "40"))
    elif name == "room":
        check("a room tile shows Testzimmer's own player", keys.get("sel") == "2" and keys.get("vol") == "23", line)
    elif name == "offline":
        check("no answer shows the offline state, the app still running",
              keys.get("ok") == "0" and keys.get("status") == '"Offline"', line)


def app_printed(log: Path) -> list:
    """The app's own lines so far, `print()` and its end, without the `pyapp: ` prefix."""
    return [line.removeprefix("pyapp: ") for line in log.read_text(errors="replace").splitlines() if line.startswith("pyapp: ")]


def printed_names_nothing(log: Path) -> None:
    """PLG-125: a development image sends these lines to the broker, so a room is only its slot and name length."""
    lines = app_printed(log)
    expected = ("shown 1 6 ", "tap play 6", "tap next 6", "tap volume 6", "tap room 2 10", "shown 2 10 ",
                "unreachable 10 http: ", "tap next 10", "refused next http: ")
    unsaid = [start for start in expected if not any(line.startswith(start) for line in lines)]
    check("a room is printed as its slot and name length", not unsaid, f"no line starts with {unsaid}")
    private = {*ROOMS, "127.0.0.1", *(text for track in mock_sonos.SOURCES["spotify"]["tracks"] for text in track[:3])}
    leaked = [line for line in lines if any(text in line for text in private)]
    check("no printed line holds a room name, a title or an address", not leaked, str(leaked))


def a_tap_while_the_speaker_is_asked_stands() -> None:
    """The app's script against a stand-in lumilang and speaker: a poll older than the finger must not decide a tap."""
    keys, sent = {}, []
    lumilang = types.ModuleType("lumilang")
    lumilang.get, lumilang.set = keys.get, lambda **values: keys.update(values)
    lumilang.on = lumilang.every = lambda *_: None
    lumilang.ssdp = types.SimpleNamespace(search=lambda *_: [])
    script = {}
    sys.modules["lumilang"] = lumilang
    try:
        exec(compile(APP.read_text(), str(APP), "exec"), script)
    finally:
        del sys.modules["lumilang"]
    script["rooms"][:] = [["Muster", "", ""]]
    script["soap"] = lambda host, service, action, *rest, **named: sent.append(action) or ["PLAYING"]
    script["playing_now"] = lambda name, host: ({"play": 1, "status": "Spielt", "vol": 20}, "", "")
    script["refresh"]()
    keys.update(vol=40)   # a fader lift; a play tap too, but an older poll has put `play` back to 1
    script["refresh"]()   # before either verb is handled
    check("a fader lift stands until its verb is handled", keys["vol"] == 40, str(keys["vol"]))
    script["play"]()
    check("a play tap pauses a playing speaker whatever the document's play holds", "Pause" in sent and "Play" not in sent, str(sent))


def drive(panel, ports, ssdp_port, speakers, log: Path):
    """Each step judged, the mock stopped after `room` and started again after `offline`; the steps seen."""
    steps = []
    for line in panel.stdout:
        if not line.startswith("STEP "):
            continue
        name, held = line.split()[1:3]
        steps.append(name)
        keys = dict(re.findall(r'(\w+)=("(?:[^"\\]|\\.)*"|\S*)', line.split(" ", 3)[3]))
        judge(name, held, keys, line.strip(), ports)
        if name == "room":
            speakers.terminate()
            speakers.wait()
        elif name == "offline":   # the mock stays away until the tap made without it has been refused
            eventually(lambda: any(line.startswith("refused next ") for line in app_printed(log)), True)
            speakers = mock(ports, ssdp_port)
        panel.stdin.write("go\n")
        panel.stdin.flush()
    return steps, speakers


def main() -> int:
    a_tap_while_the_speaker_is_asked_stands()
    ports, ssdp_port = [free_port(), free_port()], free_port(socket.SOCK_DGRAM)
    with tempfile.TemporaryDirectory() as scratch:
        binary = build(Path(scratch), ssdp_port)
        if not binary:
            return 1
        shipped_has_no_dev_protocol(binary)
        speakers = mock(ports, ssdp_port)
        log = Path(scratch) / "panel.log"
        with log.open("w") as stderr:
            panel = subprocess.Popen([str(binary), str(APP)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr, text=True)
        try:
            steps, speakers = drive(panel, ports, ssdp_port, speakers, log)
            panel.wait(timeout=30)
        finally:
            panel.kill()
            speakers.kill()
            sys.stderr.write(log.read_text(errors="replace"))
        printed_names_nothing(log)
    check("every step ran", steps == ["found", "play", "next", "volume", "room", "offline", "back", "closed", "last_write"], str(steps))
    print(f"test_sonos_app: {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
