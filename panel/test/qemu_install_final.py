#!/usr/bin/env python3
"""An installed image is final, on QEMU esp32s3 (OTA-20): replays of a USB install and of an update pushed over the air, no verdict injected.

    python3 panel/test/qemu_install_final.py [--no-build] [--work DIR] [--panel BUILD_DIR] [--only NAME ...]

Two kinds of image on probation, one flash file each, ended by a power cycle or by a restart the panel makes itself:
  handover   the probe's `boot panel` (a person at the cable): the first frame confirms it, so
             cycle     a power cycle once the first frame is drawn boots the panel,
             darkhand  the same with a display that does not start: still kept, and its console answers,
             restart   the settings sheet's Restart (a restart the panel makes for setup) boots the panel;
  pushed     the same image with otadata on probation and no handover mark, as an update leaves it: it still needs the network,
             owner     store 404 on the pinned manifest, broker up, past the minute: confirmed, the cycle boots the panel,
             early     broker up, inside the minute: the cycle boots the probe,
             offline   no broker, no store, past the minute: the cycle boots the probe,
             creds     the owner's path: stored Wi-Fi, no setup line, the store 404s, a power cycle two minutes in boots the panel,
             loop      an update kept at its minute, then 3 panics: the image before it boots (OTA-21),
             handloop  an install kept at its first frame, then 3 panics: still the panel, crash_loop in its health,
             hold      FOLLOW HOLD: the manifest checks stop reaching the store,
             badsig    the store answers a manifest that does not verify: still kept by the broker session,
             failing   an update whose manifest check 404s: rolled back at the deadline, and the power cycles after it boot the image before it,
             dark      an update whose display does not start: rolled back after its minute, whatever else would keep it,
             confirm   broker only (the panel has its identity, the minute not ended); `confirm` on the console at the cable says "confirmed <version>", then "already confirmed",
                       and the cycle boots the panel (RESTART names CONFIRM as the way out first).
`--panel` runs a build made elsewhere (a control: main's, where the expectations that need OTA-20 fail). Exit 0 when
every check passed. Full lab only.
@req OTA-20 @req OTA-4 @req OTA-19
"""
import argparse
import http.server
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import qemu_install_confirm as base  # noqa: E402  - the QEMU console harness, the first-flash image and the NVS seeding
from mqtt_recorder import Recorder  # noqa: E402
from qemu_python import Panel  # noqa: E402

first, espsim, check, seeded, ROOT = base.first, base.espsim, base.check, base.seeded, base.ROOT
PROBE, OTA_0, OTA_1 = base.PROBE, base.OTA_0, base.OTA_1
NAME = "installfinal"
PANEL = ROOT / "panel" / "sets" / "esp32s3" / NAME / "build"
STORE_PORT, BROKER_PORT = 8073, 18831
PINNED = f"http://10.0.2.2:{STORE_PORT}/sets/bbe7f741/firmware.json"   # what `follow` stored; the store has nothing there
CONFIG = "id=qemu-final ctrl=ST7789 bus=spi w=320 h=240 sig=1,2,3,4,5,6,7"
KEEPING = r"cancelling the rollback"
WAITING = r"has not reached its update origin yet"
BROKER_UP = r'@@MQTT \{"up":true'
ASKING = r'"t":"confirm","state":"asking"'
WITHOUT_DISPLAY = r"running on without it"
LOADED = "Loaded app from partition at offset 0x{:x}"


class Store(http.server.BaseHTTPRequestHandler):
    """The update store: it answers 404 to everything, or 200 with a body no manifest parser takes when `junk` (set by the run after serving starts), and counts what it was asked."""
    asked, junk = [], False

    def log_message(self, *args):
        pass

    def do_GET(self):
        Store.asked.append(self.path)
        if not Store.junk:
            self.send_error(404)
            return
        body = b"not a manifest: its signature does not verify\n"   # the bench holds no key, so a body no parser takes stands for it
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class NetworkedBoard(Panel):
    """qemu_python's esp32s3 with the OpenCores NIC, so the panel reaches the store and the broker as 10.0.2.2."""

    def seen(self, text):
        return any(text in line for line in self.log)

    def stop(self):
        self.process.kill()
        self.process.wait()

    def widgets(self):
        return [json.loads(line[4:]) for line in self.tree() if line.startswith("@@W {")]


def nvs_image(trial, network, display=True):
    """What the page's install leaves: the configuration, its trial when `trial`, and Wi-Fi and the pinned manifest when `network`; without
    `display`, the bench's display does not start (WDOG display 1)."""
    script = ("const N = require(process.argv[1]); const rows = [...N.panelcfg(process.argv[2]), ...(process.argv[3] === '1' ? N.trial() : []),"
              "...(process.argv[4] === '1' ? [...N.wifi('bench-net', 'not-a-password'), ['ota', 'url', 'string', process.argv[5]]] : []),"
              "...(process.argv[6] === '1' ? [] : [['crash', 'display', 'u8', 1]])];"
              f"process.stdout.write(Buffer.from(N.image(rows, {base.NVS_LEN})))")
    return subprocess.run(["node", "-e", script, str(ROOT / "tools" / "nvsimage.js"), CONFIG, "1" if trial else "0", "1" if network else "0", PINNED, "1" if display else "0"],
                          check=True, capture_output=True).stdout


def install_image(name, work, trial, network, display=True):
    """The first-flash image (the probe in ota_1, the panel in ota_0) with the page's NVS."""
    flash = work / f"first-{name}.bin"
    subprocess.run([sys.executable, "tools/firstflash.py", "image", str(PANEL), str(PROBE), "--flash", "8", "-o", str(flash)],
                   cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    seeded(flash, nvs_image(trial, network, display))
    return flash


def pushed_image(name, work, network=True, display=True):
    """The same flash as an update leaves it: the probe hands over (otadata on probation), and the handover mark is wiped."""
    flash = install_image(name, work, trial=False, network=network)
    board = NetworkedBoard(flash, reboot=False)   # the restart ends QEMU: a panel the bootloader started once would roll back
    try:
        check(board.wait(first.PROBE_UP, 240) is not None, f"{name}: the flash boots the probe")
        board.send("boot panel")
        check(board.wait(r'"t":"boot","to":"panel"', 60) is not None, f"{name}: otadata is pointed at the panel")
        board.process.wait(timeout=60)
    finally:
        board.stop()
    seeded(flash, nvs_image(trial=False, network=network, display=display))   # no `setuprvt/fresh`: nobody was at the cable
    return flash


def served(store, broker):
    """Starts the store (404 everywhere) and the recording broker as asked; the function that stops them."""
    servers, recorder = [], None
    Store.asked.clear()
    Store.junk = False
    if store:
        server = http.server.ThreadingHTTPServer(("0.0.0.0", STORE_PORT), Store)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        servers.append(server)
    if broker:
        recorder = Recorder(BROKER_PORT)
        recorder.start()

    def stop():
        for server in servers:
            server.shutdown()
            server.server_close()
        if recorder:
            recorder.server.shutdown(socket.SHUT_RDWR)   # wakes accept(): a closed listener is held until it returns
            recorder.stop()
    return stop


def booted_since(board, start):
    """Which image the bootloader loaded in the console lines from `start` on: 'panel', 'probe' or None."""
    for line in reversed(board.log[start:]):
        for which, offset in (("panel", OTA_0), ("probe", OTA_1)):
            if LOADED.format(offset) in line:
                return which
    return None


def after_cycle(flash, panel_expected, what):
    """A power cycle on the same flash file: which of the two images the bootloader starts."""
    board = NetworkedBoard(flash)
    try:
        up = board.wait(r"@@READY|" + first.PROBE_UP, 300)
        which = booted_since(board, 0)
        check(up is not None and which == ("panel" if panel_expected else "probe"),
              f"{what}: the power cycle boots the {'panel' if panel_expected else 'probe'} (it booted {which})")
    finally:
        board.stop()


def keep_log(board, work, name):
    (work / f"{name}.log").write_text("\n".join(board.log) + "\n")


def handover_cycle(work):
    """A USB install: the glass asks for its trial (the first frame is drawn); a power cycle then."""
    flash = install_image("cycle", work, trial=True, network=False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(first.PROBE_UP, 240) is not None, "cycle: the install boots the probe first")
        board.send("boot panel")
        check(board.wait(ASKING, 300) is not None, "cycle: the panel draws its first frame (the trial card)")
        board.drain(5)
    finally:
        board.stop()
        keep_log(board, work, "cycle")
    after_cycle(flash, True, "cycle: handed over, first frame drawn")


def sheet_restart(board):
    """The settings sheet's Restart, the way a person reaches it: down from the top edge, scroll to the row, tap its centre."""
    width, height = espsim.panel_size()
    board.send(f"SWIPE {width // 2} 1 {width // 2} {height * 3 // 4} 300")
    deadline = time.monotonic() + 30
    row = None
    while time.monotonic() < deadline and not row:
        board.drain(1)
        row = next((widget for widget in board.widgets() if widget.get("name") == "set_restart"), None)
    if not row:
        return False
    board.send("SCROLLTO set_restart")
    board.wait(r"@@SCROLLTO \{", 10)
    row = next((widget for widget in board.widgets() if widget.get("name") == "set_restart"), row)
    board.send(f"TAP {row['cx']} {row['cy']}")
    return board.wait(r"restarting from the settings sheet", 30) is not None


def handover_restart(work):
    """A USB install whose trial was kept; then a restart the panel makes itself, as setting up Wi-Fi ends in."""
    flash = install_image("restart", work, trial=True, network=False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(first.PROBE_UP, 240) is not None, "restart: the install boots the probe first")
        board.send("boot panel")
        check(board.wait(ASKING, 300) is not None, "restart: the panel draws its first frame (the trial card)")
        board.send("screen keep")
        check(board.wait(r'"state":"kept"', 60) is not None, "restart: the configuration trial is kept (a bench verdict, which confirms no image)")
        board.drain(3)
        check(sheet_restart(board), "restart: the sheet's Restart row restarts the panel")
        mark = len(board.log)
        up = board.wait(r"@@READY|" + first.PROBE_UP, 300)
        which = booted_since(board, mark)
        check(up is not None and which == "panel", f"restart: the restart the panel made boots the panel (it booted {which})")
    finally:
        board.stop()
        keep_log(board, work, "restart")


def stored_wifi(work):
    """The owner's path: a board that kept its Wi-Fi in NVS is detected again and handed over, nobody presses Send the settings, so no
    setup line reaches the panel; the store answers 404; a power cycle two minutes in."""
    flash = install_image("creds", work, trial=True, network=True)
    stop = served(True, False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(first.PROBE_UP, 240) is not None, "creds: the board with stored Wi-Fi boots the probe")
        board.send("boot panel")
        check(board.wait(ASKING, 300) is not None, "creds: the panel draws its first frame")
        board.send("screen keep")
        check(board.wait(r'"state":"kept"', 60) is not None, "creds: the configuration it already holds is kept (a bench verdict, which confirms no image)")
        check(board.wait(r"ota: next manifest check", 600) is not None, "creds: the first manifest check has come back (404)")
        board.drain(60)
        check(not board.seen(r"restarting from|setup line"), "creds: no setup line reached the panel")
    finally:
        board.stop()
        keep_log(board, work, "creds")
        stop()
    after_cycle(flash, True, "creds: two minutes in, no setup line")


def hand(board, identity):
    """The person at the cable: RESTART names CONFIRM, `confirm` confirms, a second one says so."""
    board.send(f"RESTART {identity}")
    said = board.wait(r"@@ERR", 10)
    print(f"  --    RESTART on probation said: {said}", flush=True)
    check(said is not None and "CONFIRM" in said, "RESTART on an image on probation names CONFIRM as the way out")
    board.send("confirm")
    said = board.wait(r'"t":"image"', 30)
    check(said is not None and "confirmed " in said and board.seen(KEEPING), f"`confirm` confirms the image and says its version ({said})")
    board.send("confirm")
    said = board.wait(r'"t":"image"', 30)
    check(said is not None and "already confirmed" in said, f"a second `confirm` says it was already confirmed ({said})")


def pushed(name, work, store, broker, until, panel_expected, junk=False):
    """An update's image on probation, run until `until`, then a power cycle."""
    flash = pushed_image(name, work)
    stop = served(store, broker)
    Store.junk = junk
    board = NetworkedBoard(flash)
    try:
        check(board.wait(r"@@READY", 300) is not None, f"{name}: the pushed panel draws its home screen")
        board.drain(2)
        check(not board.seen(KEEPING), f"{name}: it is on probation, not kept at its first frame")
        up = board.wait(BROKER_UP, 300) if broker else None
        identity = re.search(r'"id":"([0-9a-f]{32})"', up or "")
        if broker:
            check(identity is not None, f"{name}: the broker accepts the panel's session")
        if until == "minute":
            ended = board.wait(KEEPING + "|" + WAITING, 900)
            check(ended is not None, f"{name}: the first minute of the loop ends with a verdict line")
            if store:
                for _ in range(40):   # the first manifest check comes a minute after the network
                    if Store.asked:
                        break
                    board.drain(5)
                check(any("/sets/bbe7f741/firmware.json" in path for path in Store.asked), f"{name}: the pinned manifest was asked for and not answered with a manifest")
            board.drain(10)   # a confirmation is written to flash a moment after its line
            print(f"  --    {name}: console at the minute: {ended}", flush=True)
        elif until == "early":
            check(not (board.seen(KEEPING) or board.seen(WAITING)), f"{name}: the minute has not ended when the cycle comes")
        else:
            hand(board, identity[1] if identity else "")
    finally:
        board.stop()
        keep_log(board, work, name)
        stop()
    after_cycle(flash, panel_expected, name)


def crash(board, what):
    """`CRASH abort` on the console: the panel resets by panic; the console line that says what came up next."""
    board.send("CRASH abort")
    return board.wait(r"@@READY|" + first.PROBE_UP, 300)


def crash_loop(work):
    """An update with no Wi-Fi to answer for (so kept at its minute, on main as here), then three panics in a row, each a few seconds
    into the boot: the image before it must boot."""
    flash = pushed_image("loop", work, network=False)
    stop = served(False, False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(KEEPING, 600) is not None, "loop: the update is kept at its minute (no credentials to answer for)")
        board.drain(10)
        for count in (1, 2):
            check(crash(board, count) is not None and board.seen("@@READY"), f"loop: panic {count} and the panel boots again")
            board.drain(5)
        mark = len(board.log)
        board.send("CRASH abort")
        up = board.wait(first.PROBE_UP, 300)   # the panel's own READY may come first: the guard runs a few seconds into the boot
        which = booted_since(board, mark)
        check(up is not None and board.seen("resets by crash in a row") and which == "probe",
              f"loop: after the third panic the image before it boots (it booted {which}); on main the update boots again")
    finally:
        board.stop()
        keep_log(board, work, "loop")
        stop()


def handover_loop(work):
    """A USB install, kept at its first frame, then three panics: it stays on the panel and says crash_loop."""
    flash = install_image("handloop", work, trial=True, network=False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(first.PROBE_UP, 240) is not None, "handloop: the install boots the probe first")
        board.send("boot panel")
        check(board.wait(ASKING, 300) is not None, "handloop: the panel draws its first frame")
        board.send("screen keep")
        check(board.wait(r'"state":"kept"', 60) is not None, "handloop: the configuration trial is kept")
        board.drain(5)
        for count in (1, 2, 3):
            mark = len(board.log)
            up = crash(board, count)
            check(up is not None and booted_since(board, mark) == "panel", f"handloop: panic {count} and the panel boots again, never the probe")
            board.drain(5)
        board.send("HEALTH")
        check(board.wait(r'"crash_loop":true', 30) is not None, "handloop: the third boot says crash_loop in its health")
    finally:
        board.stop()
        keep_log(board, work, "handloop")


def hold(work):
    """FOLLOW HOLD at the first frame: no manifest check reaches the store in three minutes; the same update without it asks (owner)."""
    flash = pushed_image("hold", work)
    stop = served(True, False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(r"@@READY", 300) is not None, "hold: the pushed panel draws its home screen")
        board.send("FOLLOW HOLD")
        check(board.wait(r"@@FOLLOW", 30) is not None, "hold: FOLLOW HOLD is answered")
        board.drain(180)
        check(not Store.asked, f"hold: the store was not asked for a manifest in three minutes ({Store.asked})")
    finally:
        board.stop()
        keep_log(board, work, "hold")
        stop()


def failing_manifest(work):
    """An update whose manifest check never succeeds (404): rolled back at the deadline, then every power cycle boots the image before it."""
    flash = pushed_image("failing", work)
    stop = served(True, False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(WAITING, 300) is not None, "failing: the update is not kept at its minute")
        check(board.wait(r"did not confirm in time", 600) is not None, "failing: it is rolled back at the deadline")
        check(board.wait(first.PROBE_UP, 300) is not None, "failing: the image before it boots after the rollback")
    finally:
        board.stop()
        keep_log(board, work, "failing")
        stop()
    after_cycle(flash, False, "failing: the first power cycle after the rollback")
    after_cycle(flash, False, "failing: the second")


def pushed_without_display(work):
    """An update that would be kept at its minute (no credentials to answer for), but whose display does not start."""
    flash = pushed_image("dark", work, network=False, display=False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(WITHOUT_DISPLAY, 300) is not None and board.wait(r"@@READY", 60) is not None, "dark: the update runs on without its display")
        check(board.wait(first.PROBE_UP, 400) is not None, "dark: the image before it boots after the minute")
        check(not board.seen("cancelling the rollback"), "dark: the update was never kept")
    finally:
        board.stop()
        keep_log(board, work, "dark")
    after_cycle(flash, False, "dark: after the rollback")


def handover_without_display(work):
    """A USB install whose display does not start: it stays, so a corrected setup line can follow, its trial's deadline or not."""
    flash = install_image("darkhand", work, trial=True, network=False, display=False)
    board = NetworkedBoard(flash)
    try:
        check(board.wait(first.PROBE_UP, 240) is not None, "darkhand: the install boots the probe first")
        board.send("boot panel")
        check(board.wait(WITHOUT_DISPLAY, 300) is not None and board.wait(KEEPING, 60) is not None, "darkhand: the panel runs on without its display and is kept")
        board.drain(120)
        check(not board.seen("did not confirm in time") and booted_since(board, 0) == "panel", "darkhand: two minutes on it is still the panel")
        board.send("HEALTH")
        check(board.wait(r"^@@HEALTH ", 60) is not None, "darkhand: its console answers")
    finally:
        board.stop()
        keep_log(board, work, "darkhand")
    after_cycle(flash, True, "darkhand: a power cycle later")


SCENARIOS = {
    "dark": pushed_without_display,
    "darkhand": handover_without_display,
    "creds": stored_wifi,
    "loop": crash_loop,
    "hold": hold,
    "badsig": lambda work: pushed("badsig", work, True, True, "minute", True, junk=True),
    "handloop": handover_loop,
    "failing": failing_manifest,
    "cycle": handover_cycle,
    "restart": handover_restart,
    "owner": lambda work: pushed("owner", work, True, True, "minute", True),
    "early": lambda work: pushed("early", work, True, True, "early", False),
    "offline": lambda work: pushed("offline", work, False, False, "minute", False),
    "confirm": lambda work: pushed("confirm", work, False, True, "hand", True),
}


def main():
    global PANEL
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--only", nargs="+", choices=sorted(SCENARIOS))
    parser.add_argument("--panel", help="a panel build directory other than this tree's (a control: main's)")
    parser.add_argument("--build-only", action="store_true")
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--work", default="/tmp/qemu_install_final")
    args = parser.parse_args()
    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    if not args.no_build:
        subprocess.run([sys.executable, "probe/test/qemu_fp.py", "esp32s3", "--build-only"], cwd=ROOT, check=True)
        uri = f"mqtt://10.0.2.2:{BROKER_PORT}"
        environment = {key: value for key, value in os.environ.items()
                       if not key.endswith(("MQTT_CA", "MQTT_LINK_CA", "MQTT_CN", "MQTT_LINK_CN", "BUILD_WINS"))}
        environment.update(PANEL_TREE_DUMP="1", PANEL_CRASH_TEST="1", PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=f"http://10.0.2.2:{STORE_PORT}/",
                           MQTT_LINK_URI=uri, MQTT_LINK_ID="admin", MQTT_LINK_PASS="recorder",
                           PANEL_SIM_BROKER="1", PANEL_MQTT_URI=uri, PANEL_MQTT_USER="admin", PANEL_MQTT_PASS="recorder")
        shutil.rmtree(ROOT / "panel" / "sets" / "esp32s3" / NAME, ignore_errors=True)   # CMake reads the environment once
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link", "--name", NAME],
                       cwd=ROOT, check=True, env=environment)
    if args.build_only:
        return 0
    if args.panel:
        PANEL = Path(args.panel)
    for name in args.only or SCENARIOS:
        print(f"{name}:", flush=True)
        SCENARIOS[name](work)
    print("qemu install final: " + ("FAILED " + str(len(first.fails)) if first.fails else "ok"))
    return 1 if first.fails else 0


if __name__ == "__main__":
    sys.exit(main())
