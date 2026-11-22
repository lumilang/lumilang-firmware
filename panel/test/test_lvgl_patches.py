#!/usr/bin/env python3
"""test_lvgl_patches - panel/main/patches/lvgl/ applied to the host LVGL, and doing what it says.

    python3 panel/test/test_lvgl_patches.py

Builds test_lvgl_patches.c against harness.py's host LVGL (the patched build
every host tier takes) and runs it. Exit 0 passed, 1 failed, 2 could not build.

@req CAP-1 @req REG-7 @req MEA-8 @req UI-171
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent.parent / "plugin" / "host"))
import harness  # noqa: E402


def main():
    try:
        lib = harness.build_lvgl(quiet=True, depth=harness.WITH_OBJECTS)
        exe = harness.BUILD / "test_lvgl_patches"
        units = [(HERE / "test_lvgl_patches.c", "test_lvgl_patches")]
        objs, _ = harness.compile_all(units, [harness.OPT, "-std=gnu17", "-g"] + harness.lv_flags(harness.WITH_OBJECTS),
                                      harness.BUILD / "obj-lvgl-patches", "test_lvgl_patches")
        harness.link(objs, exe, extra=[str(lib), f"-Wl,-rpath,{lib.parent}"])
    except harness.Refused as e:
        print(f"test_lvgl_patches: could not build: {e}", file=sys.stderr)
        return 2
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout + r.stderr, end="")
    if r.returncode:
        print(f"FAIL  exit {r.returncode}" + (" (an LVGL assert)" if r.returncode == -6 else ""))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
