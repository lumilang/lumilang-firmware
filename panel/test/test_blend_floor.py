#!/usr/bin/env python3
"""The hot per-pixel blends round down: LumiLang's raster spans (and the shadows drawn through them), its 8-bit mix, and LVGL's
RGB565 mix, which the esp32s3 PIE kernels are held to.

    python3 panel/test/test_blend_floor.py [--selftest]

Cuts the kernels verbatim out of lumilang/engine (blend_cost/slice.py --floor) and LVGL's lv_color_16_16_mix_inlined out of
the pinned LVGL, builds blend_floor.c with the host compiler and compares every 5- and 6-bit channel pair at every
opacity, plus random rows, with each channel's (front x m + under x (32 - m)) >> 5. LumiLang's paint rows round to nearest
and its dithered paths add an ordered threshold (UI-190); neither is checked here. test_blend_pie.py holds the PIE bodies
to LVGL's scalar loops.
--selftest plants a round-to-nearest offset in each kernel in turn and fails unless each plant is caught.
Exits 1 on a wrong pixel, a kernel that did not report, or a function that is not found.

@req UI-190
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE / "blend_cost"))
sys.path.insert(0, str(ROOT / "plugin" / "host"))
from slice import blend_functions, definition  # noqa: E402
import harness  # noqa: E402

KERNELS = ("raster_span", "raster_span_swapped", "lvgl_rgb565", "raster_8bit")
# The text each plant rewrites, what it becomes, and the kernels it must turn red: +16 of 32 in each packed channel, or +127 of 255.
PLANTS = (
    ("((((spread - under) * weight) >> 5) + under)", "((((spread - under) * weight + 16U * 0x200801U) >> 5) + under)",
     {"raster_span", "raster_span_swapped"}),   # the one mix of the shared fill (lvhook/color_fill_rgb565.h), both byte orders
    ("((((fg - bg) * mix5) >> 5) + bg)", "((((fg - bg) * mix5 + 0x2008010u) >> 5) + bg)", {"lvgl_rgb565"}),
    ("b * (255 - a)) / 255)", "b * (255 - a) + 127) / 255)", {"raster_8bit"}),
)


def cut():
    lvgl = harness.LVGL_DEP.path / "src" / "draw" / "sw" / "blend" / "lv_draw_sw_blend_private.h"
    if not lvgl.is_file():
        sys.exit(f"test_blend_floor: no LVGL source at {lvgl}")
    return blend_functions(ROOT / "lumilang" / "engine", floor=True) + "\n\n" + definition(lvgl, r"^static inline uint16_t LV_ATTRIBUTE_FAST_MEM lv_color_16_16_mix_inlined\(")


def run(text, scratch):
    """Each kernel's (pixels, wrong) for the cut `text`, or None when the build or the run fails."""
    (scratch / "blend_floor_cut.inc").write_text(text)
    binary = scratch / "blend_floor"
    build = subprocess.run(["cc", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", f"-I{scratch}", "-o", str(binary), str(HERE / "blend_floor.c")],
                           capture_output=True, text=True)
    if build.returncode:
        print(build.stderr[-2000:])
        return None
    ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=300)
    if ran.returncode or "@@FLOOR done" not in ran.stdout:
        return None
    return {name: (int(pixels), int(wrong)) for name, pixels, wrong in re.findall(r"@@FLOOR (\w+) (\d+) (\d+)", ran.stdout)}


def selftest(text, scratch):
    """Each plant turns exactly its kernels red."""
    for old, new, caught in PLANTS:
        if text.count(old) != 1:
            sys.exit(f"test_blend_floor: selftest cannot plant in {sorted(caught)}: {old!r} found {text.count(old)} times")
        planted = run(text.replace(old, new), scratch)
        red = {name for name, (_, wrong) in (planted or {}).items() if wrong}
        if planted is None or red != caught:
            sys.exit(f"test_blend_floor: selftest FAIL, a nearest plant in {sorted(caught)} turned {sorted(red)} red")
        print(f"selftest: a nearest plant in {', '.join(sorted(caught))} is caught")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--selftest", action="store_true", help="plant a round-to-nearest offset in each kernel and require it caught")
    arguments = parser.parse_args()
    text = cut()
    with tempfile.TemporaryDirectory() as scratch:
        scratch = Path(scratch)
        results = run(text, scratch)
        if results is None or set(results) != set(KERNELS):
            sys.exit(f"test_blend_floor: a kernel did not report: {sorted(results or ())}")
        bad = {name: counts for name, counts in results.items() if counts[1] or not counts[0]}
        for name, (pixels, wrong) in results.items():
            print(f"{name}: {wrong} of {pixels:,} pixels off the rounded-down mix")
        if bad:
            sys.exit(f"test_blend_floor: FAIL, {', '.join(bad)} round otherwise than down")
        if arguments.selftest:
            selftest(text, scratch)
    print("test_blend_floor: ok")


if __name__ == "__main__":
    main()
