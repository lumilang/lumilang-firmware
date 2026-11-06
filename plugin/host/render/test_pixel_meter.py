#!/usr/bin/env python3
"""@req MEA-8 - the pixel meter counts the pixels a draw rasterises, by kind and in calls, and a build without it draws and reports as before.

    python3 plugin/host/render/test_pixel_meter.py

BOXES: on a 320x240 page one opaque 100x50 box adds exactly 5,000 flat pixels and one flat call to the blank page's; two stacked
add 10,000 (the covered 5,000 count twice); a translucent box over a ramp counts the ramp as kernel and the veil as blend, 5,000
each; a box with `fill-glow` counts its box in kernel; a rounded box's flat and masked pixels are its box (the masked ones an
upper bound). PATCH: the first draw and a patch's redraw are reported apart, the redraw against the area it flushed. SHAPE: the
JSON keys, overdraw, vs_flushed and kernel_share are what raster_px, screen_px, flushed_px and the kernel pixels say.
OFF: render_harness built without the meter (`build.py --no-pixel-meter`) writes the same PNG, the same @@COUNTERS but for the
raster counters, which read 0, and no @@PIXEL_METER line. Builds render_harness itself, and tier 2's render for PATCH.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402

BUILD = ROOT / "lumilang" / "render_harness" / "build.py"
HARNESS = ROOT / "lumilang" / "render_harness" / "build" / "render_harness"
BARE = ROOT / "lumilang" / "render_harness" / "build" / "render_harness-nometer"
WIDTH, HEIGHT = 320, 240
KINDS = ("flat", "blend", "masked", "kernel", "poly", "image", "text", "other")
FAILS = []


def fail(message):
    FAILS.append(message)
    print(f"FAIL  {message}")


def check(ok, message):
    print(f"{'ok  ' if ok else 'FAIL'}  {message}")
    if not ok:
        FAILS.append(message)


CLASSES = {
    "solid": {"background-color": "#c03020", "border-radius": 0, "border-width": 0},
    "round": {"background-color": "#c03020", "border-radius": 12, "border-width": 0},
    "ramp": {"background-color": "#1b2030", "gradient-to": "#8aa0c8", "gradient-direction": "to-bottom", "fill-dither": True, "border-radius": 0},
    "veil": {"background-color": "#ffffff", "background-opacity": 50, "border-radius": 0, "border-width": 0},
    "glow": {"background-color": "#fff0b0", "fill-glow": 100, "border-radius": 0, "border-width": 0},
}


def page(*classes):
    """A page of one box per class name, 100x50 px each, all at the page's centre."""
    kids = [{"type": "box", "class": name, "width": 100, "height": 50, "at": [50, 50]} for name in classes]
    return {"lumilang": 1, "id": "px", "classes": CLASSES,
            "root": {"type": "box", "width": "fill", "height": "fill", "padding": 0, "children": kids}}


def harness(executable, scratch, name, doc, *extra):
    src = Path(scratch) / f"{name}.lumi.json"
    src.write_text(json.dumps(doc))
    out = Path(scratch) / f"{name}.png"
    run = subprocess.run([str(executable), "--doc", str(src), "--size", f"{WIDTH}x{HEIGHT}", "--dpi", "150", "--out", str(out), "--counters", *extra],
                         capture_output=True, text=True)
    if run.returncode:
        sys.exit(f"{name}: render_harness exit {run.returncode}: {run.stderr[-400:]}")
    line = re.search(r"^@@PIXEL_METER (\{.*\})$", run.stderr, re.M)
    counters = json.loads(re.search(r"^@@COUNTERS (\{.*\})$", run.stderr, re.M).group(1))
    return out.read_bytes(), (json.loads(line.group(1)) if line else None), counters, run.stderr


def build(*args):
    done = subprocess.run([sys.executable, str(BUILD), *args], capture_output=True, text=True)
    if done.returncode:
        sys.exit(f"build.py {' '.join(args)}: {done.returncode}\n{done.stdout[-600:]}\n{done.stderr[-600:]}")


def boxes(scratch):
    first = {name: harness(HARNESS, scratch, name, page(*cls))[1]["first"]
             for name, cls in (("blank", ()), ("one", ("solid",)), ("two", ("solid", "solid")), ("veil", ("ramp", "veil")),
                               ("glow", ("glow",)), ("round", ("round",)))}
    blank = first["blank"]
    check(blank["raster_px"] >= WIDTH * HEIGHT and blank["flat"] >= WIDTH * HEIGHT, f"the blank page rasterises its {WIDTH * HEIGHT} pixels as flat: {blank['flat']} of {blank['raster_px']}")
    one, two = first["one"], first["two"]
    check(one["raster_px"] == blank["raster_px"] + 5000 and one["flat"] == blank["flat"] + 5000,
          f"one flat 100x50 box adds 5,000 flat pixels: {one['raster_px'] - blank['raster_px']}")
    check(one["flat_calls"] == blank["flat_calls"] + 1, f"... in one call: {one['flat_calls'] - blank['flat_calls']}")
    check(two["raster_px"] == blank["raster_px"] + 10000 and two["flat"] == blank["flat"] + 10000,
          f"two stacked boxes add 10,000, the covered ones twice: {two['raster_px'] - blank['raster_px']}")
    check(two["flat_calls"] == blank["flat_calls"] + 2, f"... in two calls: {two['flat_calls'] - blank['flat_calls']}")
    veil = first["veil"]
    check(veil["kernel"] - blank["kernel"] == 5000 and veil["blend"] - blank["blend"] == 5000,
          f"a translucent box over a ramp counts both, 5,000 kernel and 5,000 blend: {veil['kernel'] - blank['kernel']} and {veil['blend'] - blank['blend']}")
    check(veil["raster_px"] == blank["raster_px"] + 10000, f"... and nothing else: {veil['raster_px'] - blank['raster_px']}")
    check(veil["kernel_calls"] - blank["kernel_calls"] == 1, f"the ramp is one kernel call: {veil['kernel_calls'] - blank['kernel_calls']}")
    glow = first["glow"]
    check(glow["kernel"] - blank["kernel"] == 5000 and glow["raster_px"] == blank["raster_px"] + 5000,
          f"a fill-glow node counts its box in kernel: {glow['kernel'] - blank['kernel']} of {glow['raster_px'] - blank['raster_px']}")
    rounded = first["round"]
    check(rounded["raster_px"] == blank["raster_px"] + 5000 and rounded["masked"] > blank["masked"],
          f"a rounded box's flat and masked pixels are its box, the corners masked: {rounded['raster_px'] - blank['raster_px']}, "
          f"{rounded['masked'] - blank['masked']} masked")


def shape(scratch):
    _, meter, counters, _ = harness(HARNESS, scratch, "shape", page("ramp", "veil"))
    first = meter["first"]
    keys = {"raster_px", "raster_calls", "flushed_px", "overdraw", "vs_flushed", "kernel_share", "est_instr", "est_frames"}
    keys |= set(KINDS) | {f"{kind}_calls" for kind in KINDS}
    check(set(first) == keys and {"v", "screen_px", "draws", "first", "last", "total"} == set(meter), f"the JSON has the documented keys: {sorted(set(first) ^ keys)}")
    check(meter["v"] == 1 and meter["screen_px"] == WIDTH * HEIGHT, f"version 1 and screen_px {WIDTH * HEIGHT}: {meter['v']}, {meter['screen_px']}")
    check(first["raster_px"] == sum(first[kind] for kind in KINDS) and first["raster_calls"] == sum(first[f"{kind}_calls"] for kind in KINDS),
          "raster_px and raster_calls are the sums of the kinds")
    check(first["overdraw"] == round(first["raster_px"] / (WIDTH * HEIGHT), 3), f"overdraw is raster_px over screen_px: {first['overdraw']}")
    check(first["kernel_share"] == round(first["kernel"] / first["raster_px"], 3), f"kernel_share is kernel over raster_px: {first['kernel_share']}")
    check(first["vs_flushed"] == round(first["raster_px"] / first["flushed_px"], 3), f"vs_flushed is raster_px over flushed_px: {first['vs_flushed']}")
    check(first["flushed_px"] == WIDTH * HEIGHT, f"a first draw flushes the screen: {first['flushed_px']}")
    check(first["est_instr"] > 0 and first["est_frames"] == round(first["est_instr"] / 2_500_000, 3),
          f"est_frames is est_instr over a C3 frame, 2.5 M: {first['est_instr']} -> {first['est_frames']}")
    check(counters["raster_pixels"] == meter["total"]["raster_px"] and counters["screen_pixels"] == WIDTH * HEIGHT
          and counters["raster_kernel_pixels"] == meter["total"]["kernel"] and counters["raster_calls"] == meter["total"]["raster_calls"],
          "@@COUNTERS carries the same raster counts, from the same struct")


def patch(scratch):
    """A state key that recolours a box: the redraw is reported apart from the first draw, against the area it flushed."""
    classes = {"back": {"background-color": "#102030", "border-radius": 0},
               "dot": {"background-color": "#ffd060", "border-radius": 0, "border-width": 0},
               "lit": {"background-color": "#60d0ff"}}
    doc = {"lumilang": 1, "id": "patch", "classes": classes,
           "root": {"type": "box", "class": "back", "width": "fill", "height": "fill", "padding": 0,
                    "children": [{"type": "box", "class": ["dot", {"$": "sel", "eq": 1, "then": "lit"}], "width": 40, "height": 40, "at": [50, 50]}]}}
    src = Path(scratch) / "patch.lumi.json"
    src.write_text(json.dumps(doc))
    executable = clock_faces_render_binary(ROOT, f"{WIDTH}x{HEIGHT}")
    run = subprocess.run([str(executable), "--size", f"{WIDTH}x{HEIGHT}", "--dpi", "150", "--partial", "--no-tree", "--state", '{"sel":0}',
                          "--again-state", '{"sel":1}', "--doc", str(src), "--phases", "3"], capture_output=True, text=True)
    line = next((text_line for text_line in run.stdout.splitlines() if text_line.startswith("@@PHASES ")), None)
    if run.returncode or not line:
        return fail(f"render --phases: exit {run.returncode}\n{run.stdout[-500:]}\n{run.stderr[-500:]}")
    phases = json.loads(line[len("@@PHASES "):])
    first, redraw = phases["pixel_meter"]["first"], phases["pixel_meter_patch"]
    check(first["flushed_px"] == WIDTH * HEIGHT and first["raster_px"] >= WIDTH * HEIGHT, f"the first draw flushes the screen and rasterises it at least once: {first['flushed_px']}, {first['raster_px']}")
    check(0 < redraw["flushed_px"] <= WIDTH * HEIGHT // 8, f"the patch's redraw flushes the box, not the screen: {redraw['flushed_px']}")
    check(redraw["raster_px"] >= redraw["flushed_px"] and redraw["vs_flushed"] == round(redraw["raster_px"] / redraw["flushed_px"], 3),
          f"the redraw is reported against its flushed area: {redraw['raster_px']} px, {redraw['vs_flushed']}x")
    check(phases["pixel_meter"]["draws"] >= 2 and phases["pixel_meter"]["total"]["raster_px"] >= first["raster_px"] + redraw["raster_px"],
          "the total holds every draw")


def without(scratch):
    """The engine built as a board's image is (no meter) draws, counts and prints what the metered one did, less the meter."""
    build("--no-pixel-meter")
    for name, doc in (("ramp", page("ramp", "veil")), ("flat", page("solid", "round")), ("glow", page("glow"))):
        png, meter, counters, _ = harness(HARNESS, scratch, name, doc)
        bare_png, bare_meter, bare_counters, bare_stderr = harness(BARE, scratch, f"{name}-bare", doc)
        check(png == bare_png, f"{name}: the same picture with and without the meter")
        extra = {"raster_pixels", "raster_calls", "raster_kernel_pixels", "screen_pixels"}
        check(bare_meter is None and "PIXEL_METER" not in bare_stderr, f"{name}: no @@PIXEL_METER line without the meter")
        check({key: value for key, value in counters.items() if key not in extra} == {key: value for key, value in bare_counters.items() if key not in extra}
              and not any(bare_counters[key] for key in extra) and all(counters[key] for key in ("raster_pixels", "raster_calls", "screen_pixels")),
              f"{name}: every other counter equal, the raster counters 0 without the meter")


def main():
    build()
    with tempfile.TemporaryDirectory() as scratch:
        for step in (boxes, shape, patch, without):
            step(scratch)
    print("test_pixel_meter:", "FAILED" if FAILS else "ok")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
