#!/usr/bin/env python3
"""test_epd_frame - the e-paper flush's bytes, from a real LVGL I1 render.

    python3 panel/test/test_epd_frame.py

Builds test_epd_frame.c against harness.py's host LVGL with panel/main/epd_frame.h
and runs it. Exit 0 passed, 1 failed, 2 could not build.

@req HW-23
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin" / "host"))
import harness  # noqa: E402


def main():
    if len(sys.argv) > 1:
        print(__doc__.strip())
        return 0 if sys.argv[1] in ("-h", "--help") else 2
    try:
        lib = harness.build_lvgl(quiet=True)
        exe = harness.BUILD / "test_epd_frame"
        flags = [harness.OPT, "-std=gnu17", "-g", f"-I{ROOT / 'panel' / 'main'}"] + harness.lv_flags()
        objs, _ = harness.compile_all([(ROOT / "panel" / "test" / "test_epd_frame.c", "test_epd_frame")], flags,
                                      harness.BUILD / "obj-epd-frame", "test_epd_frame")
        harness.link(objs, exe, extra=[str(lib), f"-Wl,-rpath,{lib.parent}"])
    except harness.Refused as e:
        print(f"test_epd_frame: could not build: {e}", file=sys.stderr)
        return 2
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout + r.stderr, end="")
    return 1 if r.returncode else 0


if __name__ == "__main__":
    sys.exit(main())
