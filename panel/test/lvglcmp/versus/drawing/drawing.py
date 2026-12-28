#!/usr/bin/env python3
"""LumiLang against LVGL on the drawing paths the engine optimises: clipped shapes, repeats, components, gradients, arcs, shadows.

    python3 panel/test/lvglcmp/versus/drawing/drawing.py check   [--out DIR]   # builds, renders, holds the pictures (no valgrind)
    python3 panel/test/lvglcmp/versus/drawing/drawing.py measure [--out DIR]   # check, then instructions and RAM: DIR/drawing.json

What is compared and what is not: README.md beside this file. @req MEA-24
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
os.environ["LUMILANG_LV_GUARDS"] = "0"   # LVGL with its shadows and layers built in: one library, linked by both sides
sys.path[:0] = [str(HERE), str(HERE.parent)]
import cases as C   # noqa: E402
import versus as V   # noqa: E402  -Os, LVGL as a product builds it, no pixel meter: the same settings as the page's figures

WIDTH, HEIGHT = V.WIDTH, V.HEIGHT
FRAMES = 10   # alternations of two states, the mean of which is one animation frame
STATES = ("a", "one", "all", "frame")
OWN_CASES = ("clip", "meter")
# What LVGL's arm may differ from LumiLang's picture in, per case and arm: (pixels, pixels off by more than 24 of 255 in a channel).
BOUNDS = {("clip", "own96"): (600, 0), ("arcs", "c96"): (3200, 650), ("grad", "c96"): (70000, 0), ("shadow", "c96"): (25000, 500)}
# Two settings the panel's LVGL config leaves off, on here so LVGL is shown at its best (README.md).
SETTINGS = {"CONFIG_LV_DRAW_SW_SUPPORT_RGB888": "1", "CONFIG_LV_DRAW_SW_SHADOW_CACHE_SIZE": "64"}


def configure(out):
    """The reference LVGL config with SETTINGS, built under `out` so no other run's library is replaced."""
    import harness
    harness.BUILD = out / "host"
    harness.BUILD.mkdir(parents=True, exist_ok=True)
    original = harness.ref_lv_config

    def with_settings(depth):
        text = Path(original(depth)).read_text().splitlines()
        lines = [line for line in text if not any(line.startswith(f"#define {key} ") for key in SETTINGS)]
        path = harness.BUILD / "lv_target_config_drawing.h"
        header = "\n".join(lines + [f"#define {key} {value}" for key, value in SETTINGS.items()]) + "\n"
        if not path.exists() or path.read_text() != header:
            path.write_text(header)
        return path
    harness.ref_lv_config = with_settings


CASES = ("reuse", "reuseflat", "clip", "arcs", "meter", "grad", "shadow")


def arms_of(case):
    return ("lumilang", "c96") + (("own96",) if case in OWN_CASES else ())


def build(out):
    """cmp.lumilang.os as the page builds it, and arm_draw.c twice against the same LVGL."""
    import build as B
    import harness
    bindir = V.build_host(out, ("lumilang",))
    cjson, _ = B.ensure_cjson()
    library = harness.build_lvgl(quiet=True, depth=harness.SCALE_REFERENCE)
    flags = harness.lv_flags(harness.SCALE_REFERENCE)
    for arm, own in (("c96", 0), ("own96", 1)):
        objects = bindir / f"obj.{arm}"
        objects.mkdir(exist_ok=True)
        built = []
        for source in B.COMMON + [HERE / "arm_draw.c"] + B.LUMILANG_FONTS:
            target = objects / (source.stem + ".o")
            V.run([harness.CC, V.OPT, "-std=gnu17", "-w", f"-DOWN={own}", *[f"-I{p}" for p in B.includes(cjson)], *flags,
                   "-c", source, "-o", target])
            built.append(target)
        V.run([harness.CC, V.OPT, "-o", bindir / f"cmp.{arm}.os", *built, *B.WRAPS, library, "-lm", "-pthread",
               f"-Wl,-rpath,{library.parent}"])
    B.same_fonts(bindir, "os", ["lumilang", "c96", "own96"])
    return bindir


def files_of(cases, case, second=None):
    extra = ["--doc", str(cases / f"{case}.lumi.json"), "--state-file", str(cases / f"{case}.a.json")]
    return extra + (["--state2-file", str(cases / f"{case}.{second}.json")] if second else [])


def scenario(case, op, **more):
    os.environ["DRAWCASE"] = case
    return dict({"id": f"{case}-{op}", "screen": "value", "n": 1, "op": op}, **more)


def program(binary, case, op, extra, tmp):
    import suite
    text = V.run([*suite.argv_for(scenario(case, op), binary, tmp), *extra])
    if "@@REFUSED" in text:
        raise V.Fault(f"{case} {op}: refused - not a picture or a figure")
    return text


def apart(one, two):
    """(pixels that differ, pixels that differ by more than 24 of 255 in a channel)."""
    differ = [at for at in range(0, len(one), 3) if one[at:at + 3] != two[at:at + 3]]
    return len(differ), sum(1 for at in differ if max(abs(one[at + k] - two[at + k]) for k in range(3)) > 24)


def pictures(bindir, cases, out, tmp):
    """Every state of every case drawn by every arm, a changed state through a partial redraw: the arms must show one picture
    within BOUNDS, and a change must change it. PNG files into `out`/png."""
    result = {}
    (out / "png").mkdir(exist_ok=True)
    for case in CASES:
        first = {}
        for state in STATES:
            frames = {}
            for arm in arms_of(case):
                stem = out / "png" / f"{case}.{arm}.{state}"
                extra = files_of(cases, case, None if state == "a" else state) + ["--png", f"{stem}.png", "--fb", f"{stem}.fb"]
                program(bindir / f"cmp.{arm}.os", case, "draw" if state == "a" else "change",
                        extra + ([] if state == "a" else ["--bands"]), tmp)
                frames[arm] = Path(f"{stem}.fb").read_bytes()
                if len(frames[arm]) != WIDTH * HEIGHT * 3:
                    raise V.Fault(f"{case} {arm}: a frame of {len(frames[arm]) // 3} pixels, not {WIDTH}x{HEIGHT}")
                if state == "a":
                    first[arm] = frames[arm]
                elif frames[arm] == first[arm]:
                    raise V.Fault(f"{case} {arm}: state '{state}' draws the same picture as the first one: nothing changed")
            for arm in arms_of(case)[1:]:
                got, allowed = apart(frames["lumilang"], frames[arm]), BOUNDS.get((case, arm), (0, 0))
                if got[0] > allowed[0] or got[1] > allowed[1]:
                    raise V.Fault(f"picture case: {case} '{state}' differs between LumiLang and {arm} in {got}, allowed {allowed}")
                result[f"{case}.{state}.{arm}"] = {"pixels": got[0], "over24": got[1]}
        print(f"{case}: pictures hold", flush=True)
    return result


def measure(bindir, cases, case, arm, tmp):
    import suite
    binary = bindir / f"cmp.{arm}.os"
    whole = V.first_picture(scenario(case, "build"), binary, tmp, files_of(cases, case))
    total, frame_copy = V.flush_of(scenario(case, "redraw", iters=1), binary, tmp, files_of(cases, case))
    row = dict(whole, redraw=total - frame_copy)
    for name, op, iters in (("one", "change", 1), ("all", "change", 1), ("frame", "sweep", FRAMES)):
        total, copy = V.flush_of(scenario(case, op, iters=iters), binary, tmp,
                                 files_of(cases, case, name) + ["--bands"])
        row[name] = (total - copy) // iters
        row[f"{name}Screens"] = round(copy / frame_copy / iters, 3)   # pixels sent to the display, in whole screens
    # RAM [host, 64-bit pointers]: LVGL's pool and the arm's own heap, from before the screen to after it is drawn.
    text = program(binary, case, "build", files_of(cases, case), tmp)
    pool = {sample["tag"]: sample["used"] for sample in suite.at(text, "POOL")}
    heap = {sample["tag"]: sample["live"] for sample in suite.at(text, "RAM")}
    row["ram"] = pool["drawn"] - pool["init"] + heap["end"] - heap["prepared"]
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("stage", choices=("check", "measure"))
    parser.add_argument("--out", type=Path, default=Path("/tmp/versus-drawing"))
    options = parser.parse_args()
    out = options.out.resolve()
    cases = out / "cases"
    cases.mkdir(parents=True, exist_ok=True)
    configure(out)
    C.write(cases)
    with tempfile.TemporaryDirectory() as tmp:
        bindir = build(out)
        V.size_case(bindir / "cmp.lumilang.os", tmp)
        held = pictures(bindir, cases, out, tmp)
        if options.stage == "check":
            return
        import suite
        suite.need_valgrind()
        figures = {"what": f"instructions [host, x86-64, callgrind, {WIDTH}x{HEIGHT}, -Os] less the harness's pixel copy; ram in bytes",
                   "lvglSettings": SETTINGS, "pictures": held, "cases": {}, "files": {}}
        for case in CASES:
            figures["cases"][case] = {arm: measure(bindir, cases, case, arm, tmp) for arm in arms_of(case)}
            text = (cases / f"{case}.lumi.json").read_bytes()
            figures["files"][case] = {"bytes": len(text), "compressed": len(zlib.compress(text, 9))}
            print(case, json.dumps(figures["cases"][case]), flush=True)
        figures["provenance"] = V.provenance()
        (out / "drawing.json").write_text(json.dumps(figures, indent=1) + "\n")
        print(f"written to {out / 'drawing.json'}")


if __name__ == "__main__":
    main()
