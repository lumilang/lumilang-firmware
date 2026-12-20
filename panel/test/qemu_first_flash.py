#!/usr/bin/env python3
"""The first flash in QEMU (WEB-39): the image tools/firstflash.py composes, with the page's NVS image holding typed Wi-Fi
at the table's `nvs` (WEB-57, made by tools/nvsimage.js as the page makes it), boots the probe, `boot panel` boots the
panel holding that Wi-Fi, and a power cycle after its first frame boots the panel again, not the probe (OTA-20); a panel
that draws nothing (the classic ESP32's) still rolls back. esp32c3 and esp32 on the 4 MB chain table;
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
FAKE_SSID = "Fake Net"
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


def with_page_nvs(flash, panel):
    """The page's NVS image with the typed Wi-Fi, written into the flash file at the panel table's `nvs` partition."""
    table = firstflash.partitions((panel / "partition_table" / "partition-table.bin").read_bytes())
    offset, size = next((offset, size) for label, kind, subtype, offset, size in table if (label, kind, subtype) == ("nvs", 1, 2))
    script = ("const N = require('./tools/nvsimage'); const [ssid, pass, size] = JSON.parse(process.argv[1]);"
              "process.stdout.write(Buffer.from(N.image(N.wifi(ssid, pass), size)));")
    image = subprocess.run(["node", "-e", script, json.dumps([FAKE_SSID, FAKE_PASS, size])], cwd=ROOT, check=True, capture_output=True).stdout
    blob = bytearray(flash.read_bytes())
    blob[offset:offset + len(image)] = image
    flash.write_bytes(bytes(blob))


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
    with_page_nvs(flash, panel)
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
        board.send("id")
        check(board.wait(r'"t":"panel".*"wifi":true', 60) is not None and not board.seen(FAKE_PASS),
              "it holds the Wi-Fi the page's NVS image carried through the probe, and never prints the password")
        board = power_cycle(chip, board, restart, loaded.format(ota_0 if chip != "esp32" else ota_1))
        if chip == "esp32":                         # waiting for a line: one over the cable keeps the image through its restart
            board.send("boot panel")
            board.wait(PANEL_UP[chip], 300)
            board.send(f"setup ssid=Fake%20Net pass={FAKE_PASS}")
            stored = board.wait(r'"t":"setup","stored":true', 60)
            again = board.wait(PANEL_UP[chip], 300)
            check(stored is not None and board.seen(CONFIRMED), "a stored line confirms the image before it restarts")
            probes = [line for line in board.log if loaded.format(ota_1) in line]
            check(again is not None and len(probes) == 1 and not board.seen(FAKE_PASS), "the panel comes back, not the probe, and the console never prints the password")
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
