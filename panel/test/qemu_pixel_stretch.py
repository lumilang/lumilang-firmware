#!/usr/bin/env python3
"""Tall pixels stretched by the flush, end to end in QEMU: the bench glass says its pixel is 1048/1000 as wide as tall
(BOARD_PIXEL_ASPECT) and renders in bands (BOARD_FB_MODE=0), so LVGL draws 229 rows of 240 and the flush writes
some of them twice. A column of 9-row bars is shot and every glass row compared with the row map; a press at each
bar's middle lands on that bar. The touch inverse and the setup line are the host tier's (test_row_stretch.c,
test_setup_door.c): an injected stroke is already in LVGL's rows.

    python3 panel/test/qemu_pixel_stretch.py [--no-build] [--chip c3|s3]

c3 needs a full lab (it reads pixels). s3 boots the same bench under qemu-system-xtensa, which has no readable glass: it
proves LVGL's rows and the presses only, in a tinylab too. @req HW-95
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "panel" / "tools"   # espsim
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT / "panel" / "test"))
sys.path.insert(0, str(ROOT / "plugin" / "test"))
import espsim  # noqa: E402
from PIL import Image  # noqa: E402

GLASS, ASPECT, BAR, BARS = 240, 1048, 9, 25
LOGICAL = (GLASS * 1000 + ASPECT // 2) // ASPECT
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def run_espsim(*args):
    return subprocess.run(["espsim", *args], check=True, capture_output=True, text=True).stdout


def tree():
    return json.loads(run_espsim("tree", "--json"))


def logical_row(glass_row, shift=0):
    return min(max(glass_row * LOGICAL // GLASS + shift, 0), LOGICAL - 1)


def rows_match(picture, shift=0):
    """Glass rows under the bars whose colour is not the one the row map gives, and the colours seen there."""
    under = [row for row in range(GLASS) if logical_row(row, shift) < BARS * BAR]
    colours = {row: picture.getpixel((60, row)) for row in under}
    light = max(set(colours.values()), key=sum)
    return sum((colours[row] == light) != (logical_row(row, shift) // BAR % 2 == 1) for row in under), len(set(colours.values()))


def check_glass():
    """The glass after a shot of the bars: every row, the bars' heights, and a map one row off told apart."""
    with tempfile.TemporaryDirectory() as folder:
        shot = Path(folder) / "bars.png"
        run_espsim("shot", str(shot))
        picture = Image.open(shot).convert("RGB")
        check(picture.size == (320, GLASS), f"the glass is 320 x {GLASS} (is {picture.size})")
        wrong, colours = rows_match(picture)
        check(colours == 2 and wrong == 0, f"every glass row shows the bar the row map gives ({wrong} differ, {colours} colours)")
        runs, run = [], 1
        for row in range(1, BARS * BAR * GLASS // LOGICAL):
            if picture.getpixel((60, row)) == picture.getpixel((60, row - 1)):
                run += 1
            else:
                runs.append(run)
                run = 1
        check(len(runs) == BARS - 1 and set(runs) <= {BAR, BAR + 1, BAR + 2},
              f"bars are {BAR} to {BAR + 2} glass rows tall (are {sorted(set(runs))}; {GLASS - LOGICAL} rows are written twice)")
        shifted, _ = rows_match(picture, 1)
        check(shifted > 0, f"a row map one row off is told apart ({shifted} rows differ)")


def check_presses():
    """A press at the middle of each bar, in LVGL's rows, lands on that bar."""
    nodes = {node["name"]: node for node in tree() if node["name"].startswith("bar")}
    for name, node in nodes.items():
        run_espsim("down", str(node["cx"]), str(node["cy"]))
        pressed = [shown["name"] for shown in tree() if "pressed" in shown["state"]]
        run_espsim("up")
        if pressed != [name]:
            check(False, f"a press at {name}'s middle lands on {pressed}")
            break
    else:
        check(True, f"a press at the middle of each of {len(nodes)} bars lands on that bar")


def bars_document():
    bars = [{"type": "row", "id": f"bar{index}", "class": "odd" if index % 2 else "even", "width": "fill", "height": BAR,
             "on": {"tap": f"bar{index}"}, "children": []} for index in range(BARS)]
    return {"lumilang": 1, "id": "bars", "classes": {"odd": {"background_color": "#ffffff"}, "even": {"background_color": "#3050a0"}},
            "root": {"type": "col", "width": "fill", "height": "fill", "gap": 0, "padding": 0, "children": bars}}


def widgets_of(lines):
    return [json.loads(line[3:]) for line in lines]


def proof_on_esp32s3(no_build):
    """The esp32s3 image under qemu-system-xtensa: LVGL's rows, and a press at each bar's middle landing on it."""
    from qemu_python import Panel  # noqa: E402  - its harness boots the esp32s3 machine
    from test_blend_pie import sh  # noqa: E402
    build_folder = ROOT / "panel" / "sets" / "esp32s3" / "pxs3" / "build"
    if not no_build:
        environment = dict(os.environ, PANEL_SIM="1", PANEL_PSRAM="quad", BOARD_FB_MODE="0", BOARD_PIXEL_ASPECT=str(ASPECT))
        subprocess.run([sys.executable, str(ROOT / "plugin" / "plugc.py"), "--target", "esp32s3", "build", "launcher",
                        "--name", "pxs3"], check=True, env=environment)
    flash = build_folder / "flash16.bin"
    sh(f"cd {build_folder} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB -o {flash} @flash_args", check=True)
    panel = Panel(flash)
    try:
        check(panel.wait(r"@@READY", 180) is not None, "the esp32s3 image boots to @@READY")
        panel.drain(2)
        root = widgets_of(panel.tree())[0]
        check(root["w"] == 320 and root["h"] == LOGICAL, f"LVGL draws 320 x {LOGICAL} of 320 x {GLASS} (is {root['w']} x {root['h']})")
        check(panel.push(bars_document()) is not None, "the bars go up")
        panel.drain(2)
        nodes = [node for node in widgets_of(panel.tree()) if node["name"].startswith("bar")]
        landed = 0
        for node in nodes:
            panel.send(f"DOWN {node['cx']} {node['cy']}")
            panel.drain(0.5)
            pressed = [shown["name"] for shown in widgets_of(panel.tree()) if "pressed" in shown["state"]]
            panel.send("UP")
            panel.drain(0.3)
            landed += pressed == [node["name"]]
        check(landed == len(nodes) == BARS, f"a press at the middle of each of {len(nodes)} bars lands on that bar ({landed})")
    finally:
        panel.stop()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--chip", choices=("c3", "s3"), default="c3")
    args = parser.parse_args()
    if args.chip == "s3":
        proof_on_esp32s3(args.no_build)
        print("FAILED" if fails else "PASS qemu_pixel_stretch s3")
        return 1 if fails else 0
    environment = dict(os.environ, BOARD_FB_MODE="0", BOARD_PIXEL_ASPECT=str(ASPECT))
    if not args.no_build:
        subprocess.run(["espsim", "build", "launcher", "--name", "pxs"], check=True, env=environment)
    run_espsim("restart")
    run_espsim("wait-boot", "--timeout", "90")
    root = tree()[0]
    check(root["w"] == 320 and root["h"] == LOGICAL, f"LVGL draws 320 x {LOGICAL} of 320 x {GLASS} (is {root['w']} x {root['h']})")
    doc = bars_document()
    espsim.send("LUMILANG " + json.dumps(doc, separators=(",", ":")))
    time.sleep(2)
    check_glass()
    check_presses()
    run_espsim("stop")
    print("FAILED" if fails else "PASS qemu_pixel_stretch")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
