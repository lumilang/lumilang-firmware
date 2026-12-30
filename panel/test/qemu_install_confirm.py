#!/usr/bin/env python3
"""A person's confirmation is final, and a hung display start still ends a timing trial, on QEMU esp32s3 (HW-195, HW-196, OTA-19).

    python3 panel/test/qemu_install_confirm.py [--no-build] [--work DIR]

The panel is the PANEL_SIM launcher with PANEL_CRASH_TEST=1 (the trial source `hang` never leaves the boot, as the 86 box's display start did), the probe
the PROBE_QEMU image. Two runs on the 8 MB A/B table:
  a. a panel confirmed long ago, a timing change on trial whose display start never returns: the guard's timer restarts it
     after 60 s, the second boot reverts, and the old configuration runs (QEMU delivers no task-watchdog interrupt, so the
     timer's path is the one seen here, not the watchdog's);
  b. the sequence that left the 86 box black: the probe hands a page install over, its trial is kept by four corner taps, a restart within 60 s
     boots the panel, not the probe; the same restart without the taps boots the panel too (OTA-20: the handover is kept at its first frame; on main it boots the probe).
Exit 0 when every check passed. A full lab only (QEMU, the toolchains).
@req HW-195 @req HW-196 @req OTA-19
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
sys.path.insert(0, str(ROOT / "panel" / "tools"))
os.environ.setdefault("SIM_TARGET", "esp32s3")
import espsim  # noqa: E402
import qemu_first_flash as first  # noqa: E402  - the QEMU console harness and the first-flash image

NAME = "installconfirm"
PANEL = ROOT / "panel" / "sets" / "esp32s3" / NAME / "build"
PROBE = Path("/tmp/probe-qemu-esp32s3/board-probe.bin")
NVS_OFF, NVS_LEN = 0x9000, 0x6000
OTA_0, OTA_1 = 0x20000, 0x320000
OLD = "id=qemu-old ctrl=ST7789 bus=spi w=320 h=240 sig=1,2,3,4,5,6,7"
NEW = OLD.replace("qemu-old", "qemu-new").replace("w=320", "w=321")   # a change that asks the glass
ASKING = r'"t":"confirm","state":"asking"'
check = first.check


def nvs_image(line, trial, previous=None):
    """An NVS image as the page's writer lays it out: `line` stored, its trial (source `trial`, boots 0), and `previous` as panelprev."""
    script = ("const N = require(process.argv[1]); const rows = N.panelcfg(process.argv[2]);"
              "const prev = process.argv[3] ? N.panelcfg(process.argv[3]).map(([, ...r]) => ['panelprev', ...r]) : [];"
              "const trial = [['setuprvt', 'pend', 'u8', 1], ['setuprvt', 'boots', 'u8', 0], ['setuprvt', 'src', 'string', process.argv[4]]];"
              f"process.stdout.write(Buffer.from(N.image([...rows, ...prev, ...trial], {NVS_LEN})))")
    return subprocess.run(["node", "-e", script, str(ROOT / "tools" / "nvsimage.js"), line, previous or "", trial],
                          check=True, capture_output=True).stdout


def seeded(flash, image):
    blob = bytearray(flash.read_bytes())
    blob[NVS_OFF:NVS_OFF + NVS_LEN] = image
    flash.write_bytes(blob)


def merged_panel(work):
    """The panel alone, as plugc merges it: no otadata, so nothing is on probation."""
    out = work / "panel-only.bin"
    subprocess.run(f"cd {PANEL} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB -o {out} @flash_args",
                   shell=True, check=True, stdout=subprocess.DEVNULL)
    return out


def keep_console(board, path):
    path.write_text("\n".join(board.log) + "\n")


def hung_display_start(work):
    flash = merged_panel(work)
    seeded(flash, nvs_image(NEW, "hang", previous=OLD))
    board = first.Board("esp32s3", flash)
    try:
        asked = board.wait(r"no verdict in 90 s", 300)
        check(asked is not None, "a display start that never returns: the guard's timer ends the trial after 90 s")
        reverted = board.wait(r'"t":"confirm","state":"reverted".*"reason":"restarted".*"back_on":"qemu-old"', 300)
        check(reverted is not None, "the second boot reverts it, back on the old configuration")
        ready = board.wait(r"@@READY", 300)
        check(ready is not None, "and the panel runs")
        board.send("id")
        said = board.wait(r'"t":"panel"', 30)
        check(said is not None and '"id":"qemu-old"' in said, f"on the old configuration: {said}")
    finally:
        board.stop()
        keep_console(board, work / "hung.log")


def corner_centres(target):
    width, height = espsim.panel_size()
    left, top, right, bottom = target // 2, target // 2, width - target + target // 2, height - target + target // 2
    return {"top-left": (left, top), "top-right": (right, top), "bottom-right": (right, bottom), "bottom-left": (left, bottom)}


def tapped(board, point, pattern):
    board.send(f"TAP {point[0]} {point[1]}")
    return board.wait(pattern, 30)


def tap_corners(board, asking):
    """Four taps, each on the corner the panel says is shown; whether all four were reached and the kept verdict followed."""
    size = int(re.search(r'"target_px":(\d+)', asking)[1])
    target, centres, seen = re.search(r'"target":"([a-z-]+)"', asking)[1], corner_centres(size), 0
    for _ in range(4):
        said = tapped(board, centres[target], r'"state":"reached"')
        if not said:
            break
        seen += 1
        target = re.search(r'"next":"([a-z-]+)"', said)[1]
    check(seen == 4 and board.wait(r'"state":"kept"', 30) is not None, f"four corner taps keep it ({seen} reached)")
    check(board.seen(first.CONFIRMED), "and the image's probation ends with them, before the verdict is said")


def boots_after_reset(board, flash, taps):
    """A power cycle inside the 60 s the panel's own check needs: which image comes up."""
    board.stop()
    board = first.Board("esp32s3", flash)
    up = board.wait(r"@@READY|" + first.PROBE_UP, 300)
    loaded = "Loaded app from partition at offset 0x{:x}"
    panel_booted, probe_booted = board.seen(loaded.format(OTA_0)), board.seen(loaded.format(OTA_1))
    if taps:
        check(up is not None and panel_booted and not probe_booted, "a reset within 60 s boots the panel, not the probe")
        board.send("id")
        said = board.wait(r'"t":"panel"', 30)
        check(said is not None and '"id":"qemu-new"' in said, f"on the confirmed configuration: {said}")
    else:
        check(up is not None and panel_booted and not probe_booted, "without the taps the same reset boots the panel too: the install was kept at its first frame (OTA-20)")
    return board


def confirmed_install(work, taps):
    """The probe hands a page install over; its trial is kept by the corners (or not); a restart within 60 s."""
    name = "kept" if taps else "untouched"
    flash = work / f"first-{name}.bin"
    subprocess.run([sys.executable, "tools/firstflash.py", "image", str(PANEL), str(PROBE), "--flash", "8", "-o", str(flash)],
                   cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    seeded(flash, nvs_image(NEW, "page"))
    board = first.Board("esp32s3", flash)
    try:
        check(board.wait(first.PROBE_UP, 240) is not None, "the install boots the probe first")
        board.send("boot panel")
        asking = board.wait(ASKING, 300)
        check(asking is not None and '"input":"touch"' in asking, f"the panel asks the glass for its page install: {asking}")
        if asking and taps:
            tap_corners(board, asking)
        board = boots_after_reset(board, flash, taps)
    finally:
        board.stop()
        keep_console(board, work / f"first-{name}.log")


def main():
    global PANEL
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--work", default="/tmp/qemu_install_confirm")
    parser.add_argument("--only", choices=("hung", "install"), help="one of the two runs")
    parser.add_argument("--panel", help="a panel build directory other than this tree's (a control: main plus the test hook)")
    args = parser.parse_args()
    work = Path(args.work)
    work.mkdir(parents=True, exist_ok=True)
    if not args.no_build:
        subprocess.run([sys.executable, "probe/test/qemu_fp.py", "esp32s3", "--build-only"], cwd=ROOT, check=True)
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "--name", NAME], cwd=ROOT, check=True,
                       env=dict(os.environ, PANEL_SIM="1", PANEL_PSRAM="quad", PANEL_CRASH_TEST="1"))
    if args.panel:
        PANEL = Path(args.panel)
    if args.only != "install":
        hung_display_start(work)
    if args.only != "hung":
        confirmed_install(work, taps=True)
        confirmed_install(work, taps=False)
    print("qemu install confirm: " + ("FAILED " + str(len(first.fails)) if first.fails else "ok"))
    return 1 if first.fails else 0


if __name__ == "__main__":
    sys.exit(main())
