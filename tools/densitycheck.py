#!/usr/bin/env python3
"""The panel reads LVGL's resolution only where it means the glass's pixels (APP-3).

    python3 tools/densitycheck.py check      fail on a read of LVGL's resolution in the panel's or a plugin's code
                                             outside the files ALLOWED names, or a count there that changed
    python3 tools/densitycheck.py selftest   check fails on a planted read, a second read in an allowed file and a
                                             stale allowance

LVGL's resolution is device pixels: on a 2x panel (the Android app's libpanel2x.so) twice the document. The size a
document is laid out in is lumilang_display_size(). Tests and the host harness draw on the glass and are not read.
plugin/host/test_density_twice.py checks the screens themselves.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TREES = ("panel/main/", "plugin/plugins/", "plugin/caps/", "components/")
SOURCE_SUFFIXES = (".c", ".h", ".inc", ".cpp")
READ = re.compile(r"\b(?:lv_display_get_(?:horizontal|vertical)_resolution|lv_disp_get_(?:hor|ver)_res|LV_(?:HOR|VER)_RES)\b")

# Each file that reads the glass's pixels: how many reads, and why device pixels are meant.
ALLOWED = {
    "panel/main/ctrl_channel.c": (4, "@@INFO and up/device describe the glass, and the control channel's strokes are "
                                     "device pixels; the announce's size is lumilang_display_size()"),
    "panel/main/main.c": (4, "the gesture strips take the pointer's device pixels (panel_gesture.c turns millimetres "
                             "at LUMILANG_PX of the dpi)"),
    "panel/main/panel_display.c": (6, "the flush, the dark frame and the DMA and even-pixel rounding are the glass's"),
    "panel/main/panel_rotation.c": (2, "sets the glass's resolution for a turn"),
}


def reads_in(path, text):
    """How many times `text` reads LVGL's resolution; a comment counts, so a stale one is noticed too."""
    return len(READ.findall(text)) if path.endswith(SOURCE_SUFFIXES) else 0


def problems(files, allowed=ALLOWED):
    """Findings over {path: text}: a read outside `allowed`, a count that moved, and an allowance no file needs."""
    out = []
    for path, text in sorted(files.items()):
        count = reads_in(path, text)
        if path in allowed and count != allowed[path][0]:
            out.append(f"{path}: reads LVGL's resolution {count} times, ALLOWED says {allowed[path][0]}; a new read "
                       f"that means document pixels is lumilang_display_size(), else set the count with its reason")
        elif path not in allowed and count:
            out.append(f"{path}: reads LVGL's resolution, which is twice the document on a 2x panel; use "
                       f"lumilang_display_size(), or name the file in ALLOWED with why it means device pixels")
    out += [f"{path}: allowed to read LVGL's resolution and does not exist; drop it from ALLOWED"
            for path in sorted(allowed) if path not in files]
    return out


def tracked():
    """{path: text} of every tracked source under TREES that is not a test or a fake."""
    listed = subprocess.run(["git", "-C", str(ROOT), "ls-files", "--", *TREES], capture_output=True, text=True, check=True)
    files = {}
    for path in listed.stdout.splitlines():
        name = path.rsplit("/", 1)[-1]
        if (path.endswith(SOURCE_SUFFIXES) and "/test/" not in path and "/host/" not in path
                and not name.startswith(("test_", "fake_")) and (ROOT / path).is_file()):
            files[path] = (ROOT / path).read_text(errors="replace")
    return files


def check():
    files = tracked()
    if len(files) < 100:
        print(f"densitycheck: read only {len(files)} files under {', '.join(TREES)}; the scan did not run")
        return 1
    found = problems(files)
    for line in found:
        print(f"densitycheck: {line}")
    print(f"densitycheck: {'FAIL' if found else 'ok'} ({len(files)} files)")
    return 1 if found else 0


def selftest():
    allowed = {"panel/main/glass.c": (2, "the glass")}
    clean = {"panel/main/glass.c": "w = lv_display_get_horizontal_resolution(d); h = lv_display_get_vertical_resolution(d);\n",
             "panel/main/sheet.c": "lumilang_display_size(&w, &h);\n"}
    planted = {
        "a read in another file": {"panel/main/sheet.c": "w = lv_display_get_horizontal_resolution(NULL);\n"},
        "an old LVGL name": {"plugin/plugins/x/x.c": "int w = lv_disp_get_hor_res(NULL);\n"},
        "a macro": {"components/x/x.h": "#define WIDE (LV_HOR_RES > 400)\n"},
        "a second read in an allowed file": {"panel/main/glass.c": clean["panel/main/glass.c"] * 2},
        "a stale allowance": {"panel/main/glass.c": "w = 0;\n"},
    }
    failures = []
    if problems(clean, allowed):
        failures.append(f"a clean tree fails: {problems(clean, allowed)}")
    for what, files in planted.items():
        if not problems({**clean, **files}, allowed):
            failures.append(f"{what} passes")
    if not problems({"panel/main/sheet.c": ""}, allowed):
        failures.append("an allowance for a missing file passes")
    for line in failures:
        print(f"densitycheck selftest: {line}")
    print(f"densitycheck selftest: {'FAIL' if failures else 'ok'} ({len(planted) + 1} plantings)")
    return 1 if failures else 0


if __name__ == "__main__":
    COMMANDS = {"check": check, "selftest": selftest}
    command = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    command.add_argument("command", choices=sorted(COMMANDS))
    sys.exit(COMMANDS[command.parse_args().command]())
