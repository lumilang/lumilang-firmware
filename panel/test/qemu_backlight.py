#!/usr/bin/env python3
"""The settings sheet's backlight row on the booted bench, with and without a board that dims: a dimming board shows the
slider, starts at 100 on a fresh flash, a tap on it reaches the backlight as a level, and a restart from the sheet
comes back at a second level set within the minute the flash write waits for (only the planned restart's flush keeps it); one that does not shows no slider and no level ever reaches the backlight. The bench has no
light, so a build with BOARD_BACKLIGHT_DIMS=1 stands in for the dimming board, board_qemu.c prints each level it is
told as `@@BACKLIGHT`, and the bench without it has no switch row either: it says there is no light. Tinylab or full
lab (two esp32c3 bench images, no glass read).

    python3 panel/test/qemu_backlight.py

@req UI-120
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402
from settings_pages import TILE  # noqa: E402

# A tinylab's espsim is a shell function, which a subprocess cannot call.
ESPSIM = ["espsim"] if shutil.which("espsim") else [sys.executable, str(ROOT / "panel" / "tools" / "espsim.py")]
LEVEL = re.compile(r'@@BACKLIGHT \{"level":(\d+)\}')
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def run_espsim(*arguments, environment=None):
    return subprocess.run([*ESPSIM, *arguments], check=True, stdout=subprocess.PIPE, text=True, env=environment).stdout


def levels(text):
    return [int(match[1]) for match in LEVEL.finditer(text)]


def boot():
    """Boots the last built image with its NVS erased, as a fresh flash; the console text of this boot."""
    subprocess.run([*ESPSIM, "stop"], capture_output=True)
    with open(espsim.FLASH_IMG, "r+b") as flash:   # QEMU writes NVS back into the image, so a level outlives the run
        flash.seek(espsim.NVS_OFF)
        flash.write(b"\xff" * espsim.NVS_LEN)
    run_espsim("start")   # empties the console log
    run_espsim("wait-boot", "--timeout", "180")
    return espsim.log_since(0)


def open_sheet():
    """Drags down from the top edge and opens Display; {widget name: text} once its theme field is in the tree."""
    width, height = espsim.panel_size()
    offset = espsim.log_size()
    run_espsim("drag", str(width // 2), "1", str(width // 2), str(height * 3 // 4))
    espsim.wait_for(r'@@SETTINGS \{"open":true', offset, 10)
    run_espsim("click", TILE["display"])
    deadline = time.time() + 10
    while True:
        shown = {node.get("name"): node.get("text") for node in json.loads(run_espsim("tree", "--json"))}
        if "set_mode" in shown or time.time() > deadline:
            return shown
        time.sleep(0.5)


def widget(name):
    return next(node for node in json.loads(run_espsim("tree", "--json")) if node.get("name") == name)


def boot_into_sheet(dims):
    """Builds the bench with or without a dimming backlight, boots it fresh and opens the sheet: (boot levels, sheet)."""
    environment = {key: value for key, value in os.environ.items() if key != "BOARD_BACKLIGHT_DIMS"}
    if dims:
        environment["BOARD_BACKLIGHT_DIMS"] = "1"
    run_espsim("build", "launcher", "--name", "backlight-dims" if dims else "backlight-switch", environment=environment)
    booted = levels(boot())
    return booted, open_sheet()


def without_dimming():
    booted, shown = boot_into_sheet(False)
    check("set_mode" in shown and "set_bright" not in shown and "Backlight" not in shown.values(), "no dimming: Display opens with no slider and no switch")
    check(booted == [], f"no dimming: no level reached the backlight at boot ({booted})")


def level_after(*arguments):
    """Runs one espsim command; the levels the backlight was told within 10 s."""
    offset = espsim.log_size()
    run_espsim(*arguments)
    return levels(espsim.wait_for(r"@@BACKLIGHT", offset, 10.0) or "")


def with_dimming():
    booted, shown = boot_into_sheet(True)
    check("set_bright" in shown and "Backlight" not in shown.values(), "dims: the slider and no switch row")
    check(booted[-1:] == [100], f"dims: the level is 100 before anything is touched ({booted})")
    after = level_after("click", "set_bright")
    check(after and 35 <= after[-1] <= 65, f"dims: a tap at the slider's middle sets a middle level ({after})")
    slider = widget("set_bright")
    moved = level_after("tap", str(slider["x"] + slider["w"] // 4), str(slider["y"] + slider["h"] // 2))
    check(moved and after and moved[-1] < after[-1], f"dims: a tap at its first quarter lowers the level ({moved})")
    offset = espsim.log_size()
    for step in ("sys_display_back", TILE["about"], "set_restart", "ask_yes"):   # the panel is gone before the last tap's release
        subprocess.run([*ESPSIM, "click", step], capture_output=True)
    again = levels((espsim.wait_for(r"@@READY", offset, 90.0) or "").split("@@READY")[0])
    check(moved and again[-1:] == moved[-1:], f"dims: a restart from the sheet comes back at the last level ({again})")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.parse_args()
    if not shutil.which("espsim"):
        os.environ.setdefault("SIM_DISPLAY", "none")
    try:
        without_dimming()
        with_dimming()
    finally:
        subprocess.run([*ESPSIM, "stop"], capture_output=True)
    print(f"qemu_backlight: {len(fails)} failed")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
