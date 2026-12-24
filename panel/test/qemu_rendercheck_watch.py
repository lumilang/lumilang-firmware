#!/usr/bin/env python3
"""tools/rendercheck.py's watch against QEMU esp32s3 over a recording broker, as against a board whose dn/lumilang/ its login cannot read.

    python3 panel/test/qemu_rendercheck_watch.py --module PATH [--no-build]     (a full lab: the OpenCores NIC)

The image (launcher, lumilang-remote, mqtt-link, 480x480 direct buffers) links display-fleet-private's render-check module (--module, its
debug/framebench/rendercheck.c). This process is the broker (10.0.2.2 from the guest) and the server: it sends a theme, the document and its
state on dn/lumilang/, then runs the watch with --doc/--state files and a client that sees only up/ topics. Proves: the watch turns the stream
on, so the bands of a state patch reach it; a theme of token colours and a seeded theme, given with --theme (the board's report on
up/lumilang/theme names neither), are drawn as the board draws them; the console strip the watch's own lines open is counted apart; no band differs.
@req MEA-18
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))   # the script's own directory, panel/test, is on the path already
from mqtt_recorder import Recorder, topic_matches  # noqa: E402
from qemu_python import Panel, check, fails, merged  # noqa: E402  - the QEMU esp32s3 console harness
import rendercheck  # noqa: E402

SET = "rcwatch"
BROKER_PORT = 18855
SIZE, DPI = 480, 150
COLOURS = {"mode": "dark", "colors": {"bg": "#101010", "fg": "#e7e7e7"}}
SEEDED = {"mode": "dark", "seed": "#2a6f97"}


class UpOnly:
    """The watch's client: what the recorder heard on the board's up/ topics, and lines down dn/ctrl; dn/lumilang/ stays unread."""

    def __init__(self, recorder):
        self.recorder, self.filters, self.read_at = recorder, [], 0

    def subscribe(self, topic):
        self.filters.append(topic)

    def publish(self, topic, payload):
        self.recorder.deliver(topic, payload.encode())

    def poll(self, deadline):
        while time.monotonic() < deadline:
            with self.recorder.lock:
                fresh, self.read_at = self.recorder.messages[self.read_at:], len(self.recorder.messages)
            for topic, payload in fresh:
                if "/up/" in topic and any(topic_matches(wanted, topic) for wanted in self.filters):
                    yield topic, payload
            time.sleep(0.05)


def build(module):
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith("PANEL_MQTT_") and key not in ("PANEL_OTA_KEY", "MQTT_LINK_CA", "MQTT_LINK_CN")}
    environment.update(PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_FRAMEBENCH=str(module), BOARD_LCD_H_RES=str(SIZE),
                       BOARD_LCD_V_RES=str(SIZE), BOARD_DIAGONAL_MM="115", BOARD_FB_MODE="1", PANEL_SIM_BROKER="1", MQTT_LINK_URI=f"mqtt://10.0.2.2:{BROKER_PORT}",
                       MQTT_LINK_ID="admin", MQTT_LINK_PASS="recorder", MQTT_LINK_BUILD_WINS="1")
    subprocess.run([sys.executable, str(ROOT / "plugin/plugc.py"), "--target", "esp32s3", "build", "launcher", "lumilang-remote", "mqtt-link",
                    "--name", SET], cwd=ROOT, env=environment, check=True)


def panel_id_of(recorder, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        with recorder.lock:
            for kind, _, topic in recorder.events:
                parts = topic.split("/")
                if kind == "subscribe" and len(parts) == 4 and parts[0] == "disp" and parts[2:] == ["dn", "ctrl"]:
                    return parts[1]
        time.sleep(0.5)
    return None


def watched(recorder, panel_id, theme, given_theme, work):
    """The server sends `theme`, thermostat at sp 21.5, then, once the watch has turned the stream on, a patch to 23.5; the watch's counts."""
    document = (ROOT / "lumilang/examples/thermostat/thermostat.lumi.json").read_text()
    after = json.dumps({**json.loads((ROOT / "lumilang/examples/thermostat/thermostat.state.json").read_text()), "sp": 23.5})
    send = lambda kind, payload: recorder.deliver(f"disp/{panel_id}/dn/lumilang/{kind}", payload.encode())
    send("theme", json.dumps(theme))
    send("state", json.dumps({**json.loads(after), "sp": 21.5}))
    send("doc", document)
    time.sleep(6)
    session = rendercheck.Session(panel_id, rendercheck.newest_renderer(), SIZE, SIZE, DPI, work)
    session.sent("doc", document)
    session.sent("state", after)
    session.given_theme = json.dumps(given_theme) if given_theme else None
    with recorder.lock:
        start = len(recorder.messages)

    def patch_once_streaming():
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            with recorder.lock:
                if any(topic.endswith("/up/ctrl") and b"@@BANDCFG" in payload for topic, payload in recorder.messages[start:]):
                    break
            time.sleep(0.2)
        time.sleep(3)
        send("patch", json.dumps({"sp": 23.5}))

    threading.Thread(target=patch_once_streaming, daemon=True).start()
    arguments = type("Arguments", (), {"seconds": 45, "settle": 3})()
    counts = rendercheck.follow(session, UpOnly(recorder), arguments)
    print(f"  watch: theme report {getattr(session, 'reported', None)}, panel areas {getattr(session, 'panel_areas', None)}, pictures in {session.out}", flush=True)
    return counts


def prove(panel, recorder, work):
    check(panel.wait(r"@@READY", 300) is not None, "the image with rendercheck.c boots to @@READY")
    panel_id = panel_id_of(recorder, 180)
    check(panel_id is not None, f"the panel subscribes to its dn/ctrl ({panel_id})")
    if not panel_id:
        return
    colours = watched(recorder, panel_id, COLOURS, COLOURS, Path(work) / "colours")
    check(colours["matched"] > 0 and colours["differed"] == 0, f"a theme of token colours, given with --theme: no band differs ({colours})")
    seeded = watched(recorder, panel_id, SEEDED, SEEDED, Path(work) / "seeded")
    check(seeded["matched"] > 0 and seeded["differed"] == 0, f"a seeded theme, given with --theme: no band differs ({seeded})")
    apart = colours.get("panel_layer", 0) + seeded.get("panel_layer", 0)
    check(apart > 0, f"the console strip the watch's own lines open is counted apart, not compared ({apart} bands)")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--module", required=True, help="display-fleet-private's debug/framebench/rendercheck.c")
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    arguments = parser.parse_args()
    if not Path(arguments.module).is_file():
        sys.exit(f"qemu_rendercheck_watch: no module at {arguments.module}")
    recorder = Recorder(BROKER_PORT)
    recorder.start()
    if not arguments.no_build:
        build(Path(arguments.module).resolve())
    # Real time, no -icount: with sleep=off an idle guest jumps its clock, and esp-mqtt's 1 s mid-message read times out.
    panel = Panel(merged(ROOT / "panel" / "sets" / "esp32s3" / SET / "build"), icount=None)
    with tempfile.TemporaryDirectory(prefix="qemu_rendercheck_watch-", delete=False) as work:
        try:
            prove(panel, recorder, work)
        finally:
            panel.drain(1)
            panel.stop()
            recorder.stop()
            Path("/tmp/qemu_rendercheck_watch.log").write_text("\n".join(panel.log) + "\n")
    print(f"qemu_rendercheck_watch: {len(fails)} failed (console in /tmp/qemu_rendercheck_watch.log)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
