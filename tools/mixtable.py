#!/usr/bin/env python3
# @req UI-166
"""mixtable.py - the built-in moves' two mixes against each other, exhaustively.

A built-in button's move was sampled as LVGL's style transition samples one (the curve at 255, a colour by lv_color_mix, a
number by (delta x p) >> 8) and is now sampled as a document's look is (the curve at 1024, a colour by lv_color_mix at
p x 255 / 1024, a number by delta x p / 1024). This builds tools/mixtable.c against the host LVGL (once) and prints, for each
of the seven curves, every duration of 1 to 2000 ms (LUMILANG_EASE_CAP_MS) and every time in it, the largest difference of the
mixing level, of a black-to-white colour's channel and of a number of 3, 12, 35, 127 and 255, each with the duration and time
it occurs at, and how many triples differ at all. Nothing is drawn: it is the arithmetic, not frames, that D2 of the unify
plan is held to.

    python3 tools/mixtable.py            # about half a minute
"""
import importlib.util
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location("host_harness", ROOT / "plugin" / "host" / "harness.py")
harness = importlib.util.module_from_spec(spec)
sys.modules["host_harness"] = harness
spec.loader.exec_module(harness)


def main():
    if len(sys.argv) > 1:
        print(__doc__)
        return 0
    lib = harness.build_lvgl()
    build = ROOT / "tools" / ".mixtable"
    build.mkdir(exist_ok=True)
    flags = [harness.OPT, "-std=gnu17", "-g"] + harness.WARN + [f"-I{p}" for p in (harness.HOST / "shim", harness.PANEL_MAIN)] + harness.lv_flags(None)
    objs, _ = harness.compile_all([(ROOT / "tools" / "mixtable.c", "mixtable", [])], flags, build / "obj", "mixtable")
    exe = build / "mixtable"
    harness.link(objs, exe, extra=[str(lib), f"-Wl,-rpath,{lib.parent}", "-ldl", "-lm"])
    return subprocess.run([str(exe)], check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
