#!/usr/bin/env python3
"""The first flash in QEMU (WEB-39): the image tools/firstflash.py composes boots the probe, `boot panel` boots the panel,
a power cycle after its first frame boots the panel again, not the probe (OTA-20), and the Wi-Fi sent as the page sends it
(WEB-57, one `setup ssid= pass=` line) is kept through the restart it causes; a panel
that draws nothing (the classic ESP32's) still rolls back first. esp32c3 and esp32 on the 4 MB chain table;
esp32s3 on the 8 MB A/B table, its 16 MB bootloader told 8 MB. A lab has the toolchains and QEMU; nothing is fetched.

    python3 panel/test/qemu_first_flash.py [esp32c3] [esp32s3] [esp32] [--work DIR] [--no-build]

The probe is the PROBE_QEMU image (probe/test/qemu_fp.py --build-only), the panel a PANEL_SIM `launcher` set. The classic
ESP32 has no simulated display: its panel is the shipped `esp32-4mb` image, which QEMU boots to the "needcfg" line (no
stored configuration, no pin driven). QEMU's esp32c3 keeps code it translated across a software reset, so it runs with
-no-reboot and `boot panel`'s restart is followed by a cold start on the same flash file; the others restart warm.
Exit 0 when every check passed.

@req WEB-39
@req WEB-57
@req WEB-105
"""
import argparse
import json
import os
import queue
import subprocess
import sys
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
from qemu_python import Panel, qemu_bin  # noqa: E402  - the QEMU esp32s3 console harness
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402  - the QEMU esp32c3 binary
sys.path.insert(0, str(ROOT / "tools"))
import firstflash  # noqa: E402  - the partition table reader the composer uses

# chip: (flash MB, the panel's build directory, how that build is made, its environment, ota_0 and ota_1 offsets)
CHIPS = {
    "esp32c3": (4, ROOT / "panel" / "build", [sys.executable, "panel/tools/espsim.py", "build", "launcher"],
                {"PLUG_TABLE": "chain"}, 0x10000, 0x2C0000),
    "esp32s3": (8, ROOT / "panel" / "sets" / "esp32s3" / "firstflash" / "build",
                [sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "--name", "firstflash"],
                {"PANEL_SIM": "1", "PANEL_PSRAM": "quad"}, 0x20000, 0x320000),
    "esp32": (4, ROOT / "panel" / "sets" / "esp32-4mb" / "ship" / "build",
              [sys.executable, "plugin/plugc.py", "--target", "esp32-4mb", "build", "launcher", "lumilang-remote", "mqtt-link", "--name", "ship"],
              {}, 0x10000, 0x2C0000),
}
PROBE_UP, CONFIRMED = r'"t":"state"', "cancelling the rollback"
PANEL_UP = {"esp32": r'"t":"needcfg"'}                 # every other chip prints @@READY
FAKE_PASS = "fake-pass-4Q"                        # not a credential
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


class Board(Panel):
    """One QEMU run of one chip on the flash file; `log` keeps every console line."""

    def __init__(self, chip, flash):
        screen = ["-display", "sdl", "-serial", "stdio"]
        if chip == "esp32c3":
            command = [espsim.qemu_bin(), "-M", "esp32c3", "-no-reboot",
                       "-global", "driver=timer.esp32c3.timg,property=wdt_disable,value=true"] + screen
        elif chip == "esp32":
            command = [qemu_bin(), "-M", "esp32", "-m", "4M", "-nographic"]
        else:
            command = [qemu_bin(), "-M", "esp32s3", "-m", "8M", "-icount", "shift=3,sleep=off"] + screen
        self.process = subprocess.Popen(command + ["-drive", f"file={flash},if=mtd,format=raw"],
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        env=dict(os.environ, SDL_VIDEODRIVER="dummy"), text=True, errors="replace", bufsize=1)
        self.lines, self.log = queue.Queue(), []
        threading.Thread(target=self.read, daemon=True).start()

    def seen(self, text):
        return any(text in line for line in self.log)

    def stop(self):
        self.process.kill()
        self.process.wait()                         # the flash file is closed before the next run opens it


def build(chip):
    _, _, command, environment, _, _ = CHIPS[chip]
    subprocess.run([sys.executable, "probe/test/qemu_fp.py", chip, "--build-only"], cwd=ROOT, check=True)
    subprocess.run(command, cwd=ROOT, check=True, env=dict(os.environ, **environment))


def power_cycle(chip, board, restart, loaded_line):
    """A power cycle once the panel has drawn: it was kept at its first frame (OTA-20), so the panel boots; the classic ESP32's draws nothing and rolls back."""
    drawn = chip != "esp32"
    if drawn:
        board.drain(5)
    check(board.seen(CONFIRMED) == drawn, "the image is kept at its first drawn frame" if drawn else "and is still on probation")
    board = restart()
    check(board.wait(r"@@READY|" + PROBE_UP, 240) is not None and board.seen(loaded_line),
          "a power cycle after the first frame boots the panel" if drawn else "a reset before the panel confirms boots the probe again")
    return board


def type_line(chip, board, line):
    """A console line to the panel. QEMU's classic ESP32 raises no receive timeout, so its driver hands bytes on only once
    enough are waiting: blank lines behind the line get it there."""
    board.send(line + ("\n" * 128 if chip == "esp32" else ""))


def send_wifi(chip, board, restart, probe_line):
    """The Wi-Fi as the page sends it (WEB-57): its own `setup` line after the panel is up, never in an image. The panel stores it,
    confirms itself and restarts; the run goes on with the board that comes back, which names the network it holds."""
    probes = sum(probe_line in line for line in board.log)
    type_line(chip, board, f"setup ssid=Fake%20Net pass={FAKE_PASS}")
    stored = board.wait(r'"t":"setup","stored":true', 60)
    if chip == "esp32":                             # nothing drawn has confirmed it: the line itself must, or the restart rolls back
        check(stored is not None and board.wait(CONFIRMED, 30) is not None, "a stored Wi-Fi line confirms the image before it restarts")
    else:                                           # kept since its first frame: no second confirmation is printed
        check(stored is not None, "the panel stores the Wi-Fi line")
    if chip == "esp32c3":                           # -no-reboot: the restart ends QEMU, and the run goes on cold
        board.process.wait(timeout=60)
        board, probes = restart(), 0
    check(board.wait(PANEL_UP.get(chip, r"@@READY"), 300) is not None and sum(probe_line in line for line in board.log) == probes,
          "and the panel comes back, not the probe")
    type_line(chip, board, "id")
    check(board.wait(r'"t":"panel".*"wifi":true', 60) is not None and not board.seen(FAKE_PASS),
          "holding the Wi-Fi, and never printing the password")
    return board


def check_beside(hello, flash, ota_0):
    """The hello names the panel in ota_0 by the build the site publishes for it (WEB-105)."""
    panel_build = firstflash.app_build(flash.read_bytes()[ota_0:ota_0 + 0x1000])
    beside = json.loads(hello[hello.index("{"):]).get("beside", {}) if hello else {}
    check(panel_build is not None and beside.get("slot") == "ota_0" and beside.get("build") == panel_build,
          f"and names the panel beside it, ota_0 build {panel_build}: {beside}")


def prove(chip, work):
    size, panel, _, _, ota_0, ota_1 = CHIPS[chip]
    print(f"{chip}, {size} MB:", flush=True)
    flash = work / f"first-{chip}.bin"
    subprocess.run([sys.executable, "tools/firstflash.py", "image", str(panel), f"/tmp/probe-qemu-{chip}/board-probe.bin",
                    "--flash", str(size), "-o", str(flash)], cwd=ROOT, check=True)
    loaded, consoles = "Loaded app from partition at offset 0x{:x}", []
    board = Board(chip, flash)

    def restart():
        board.stop()
        consoles.extend(board.log + ["--- power cycle ---"])
        return Board(chip, flash)
    try:
        up = board.wait(PROBE_UP, 240)
        check(up is not None and board.seen(loaded.format(ota_1)), f"the image boots the probe, from ota_1 at {ota_1:#x}")
        board.send("hello")
        hello = board.wait(r'"t":"hello","fwk":"probe"', 60)
        check(hello is not None, "and the probe answers hello")
        check_beside(hello, flash, ota_0)
        board.send("boot panel")
        check(board.wait(r'"t":"boot","to":"panel"', 60) is not None, "boot panel points otadata at ota_0 and restarts")
        if chip == "esp32c3":                       # -no-reboot: the restart ends QEMU, and the run goes on cold
            board.process.wait(timeout=60)
            board = restart()
        ready = board.wait(PANEL_UP.get(chip, r"@@READY"), 300)
        check(ready is not None and board.seen(loaded.format(ota_0)), f"the panel boots, from ota_0 at {ota_0:#x}")
        board = power_cycle(chip, board, restart, loaded.format(ota_0 if chip != "esp32" else ota_1))
        if chip == "esp32":                         # nothing is drawn, so the cycle rolled back to the probe: the panel again
            board.send("boot panel")
            board.wait(PANEL_UP[chip], 300)
        board = send_wifi(chip, board, restart, loaded.format(ota_1))
    finally:
        board.stop()
        (work / f"{chip}.log").write_text("\n".join(consoles + board.log) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("chips", nargs="*", help="esp32c3, esp32s3, esp32 (default: all)")
    parser.add_argument("--work", default="/tmp/qemu_first_flash")
    parser.add_argument("--no-build", action="store_true", help="reuse the probe and panel builds already there")
    args = parser.parse_args()
    work = Path(args.work)
    work.mkdir(parents=True, exist_ok=True)
    unknown = set(args.chips) - set(CHIPS)
    if unknown:
        parser.error(f"no such chip: {', '.join(sorted(unknown))}")
    for chip in args.chips or CHIPS:
        if not args.no_build:
            build(chip)
        prove(chip, work)
    print(f"qemu first flash: {'FAILED ' + str(len(fails)) if fails else 'ok'}", flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
