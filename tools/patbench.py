#!/usr/bin/env python3
"""patbench - a reference suite of the document patterns that drive render cost, measured per phase.

    patbench.py gen OUT                       write every case's document and states to OUT
    patbench.py list                          the cases, the pattern each stands for, its sizes
    patbench.py run [CASE ...] [--tiers T] [--json OUT] [-j N] [--tree DIR]
    patbench.py check [--tiers T] [--strict]  this tree against benchmarks/pattern-baseline.json
    patbench.py record [--baseline] [--pr N] [--from RUN]   append rows to the history; --baseline rewrites it
    patbench.py table [--json RUN]            the baseline (or a run) as a markdown table
    patbench.py mine DOC ...                  count each pattern in real documents

Each pattern is a small generated document at two or three sizes, a defined state and two
patches: one changing a key the pattern reads, one changing a key nothing reads. The
instruments are rendercost's (host_render.c --phases): `callgrind` x86-64 Ir per phase
(labs; CI runners have no valgrind), `meter` wasm32 instructions per phase (the CI tier),
`wamr` wasm32 heap and LVGL pool and widget count. Every recorded figure is a count or bytes;
two runs agree. benchmarks/pattern-history.csv is appended, never re-sorted (#1606).

@req MEA-5
"""
import argparse
import concurrent.futures
import csv
import importlib.util
import json
import math
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path
from lumilangvalues import calc, pick, read  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "benchmarks" / "pattern-baseline.json"
HISTORY = ROOT / "benchmarks" / "pattern-history.csv"
VERSION = "1"
SIZE = "480x320"
FRAMES = 10                       # steady frames; intro and settle are host_render's fixed 30
TIERS = ("callgrind", "meter", "wamr")
TOL = {"ir": 0.01, "bytes": (0.005, 16)}   # warn past these; counts must match exactly

CAP = 127   # the suite's repeat size, held at the old ceiling so its documents stay what benchmarks/pattern-baseline.json measured
CLASSES = {"c": {"background-color": "accent"}, "d": {"background-color": "surface-2"},
           "p": {"fill-color": "accent"}, "on": {"background-color": "on-accent"},
           "k": {"background-color": "surface-2", "border-radius": "1mm",
                 "while": [{"state": read("on", eq=1), "background-color": "accent"}]}}


# ---------------------------------------------------------------- the patterns

def grid(n):
    r = int(math.isqrt(n))
    return r, -(-n // r)


def cells(n):
    """The first n cells of the smallest near-square grid holding n: (row, col, rows, cols)."""
    R, C = grid(n)
    return [(k // C, k % C, R, C) for k in range(n)]


def pos(k, n):
    return (k + 0.5) * 100 / n          # exact in binary at the grid sizes used


def sized(at, cls="c"):
    return {"type": "box", "at": at, "width": calc("cell"), "height": calc("cell"), "class": cls}


def shapes(kids, **kw):
    return {"type": "shapes", "id": "g", "width": "100%", "height": "100%", "children": kids, **kw}


def page(kids, kind="box", **kw):
    return {"type": kind, "id": "page", "width": "fill", "height": "fill", "padding": 0,
            "children": kids if isinstance(kids, list) else [kids], **kw}


def tri(k, n):
    """Three point expressions per point pair around a ring, turntable-style: they read `yaw`."""
    a = round(k * 360 / n, 2)
    return [[calc(f"50 + {r} * cos({a + d} - yaw)"), calc(f"50 + {r * 0.8:.2f} * sin({a + d} - yaw)")]
            for r, d in ((20 + k % 7, 0), (30 + k % 5, 2.5), (30 + k % 5, -2.5))]


def run_written(n):
    R, C = grid(n)
    return page(shapes([sized([pos(c, C), pos(r, R)]) for r in range(R) for c in range(C)]))


def run_flat(n):
    R, C = grid(n)
    out = []
    for r in range(R):
        for c0 in range(0, C, CAP):
            at = {"x": calc(f"(i+{c0 + 0.5})*100/{C}"), "y": pos(r, R)}
            out.append({"type": "repeat", "count": min(CAP, C - c0), "children": [sized(at)]})
    return page(shapes(out))


def run_nested(n):
    R, C = grid(n)
    out = []
    for r0 in range(0, R, CAP):
        inner = [{"type": "repeat", "count": min(CAP, C - c0), "children": [sized(
            {"x": calc(f"(i+{c0 + 0.5})*100/{C}"), "y": calc(f"(row+{r0 + 0.5})*100/{R}")})]}
            for c0 in range(0, C, CAP)]
        out.append({"type": "repeat", "count": min(CAP, R - r0), "as": "row", "children": inner})
    return page(shapes(out))


def repeat_lines(count, state=False):
    """`count` near-identical lines in one `shapes` group as ONE flat repeat with `as` (the #3297 case): each line's two points read the
    instance index, the tip also the state key `v` when `state`. The same document `lit`/`rep`/`repx` of the repeat-cost
    re-measurement used, so its numbers carry over."""
    tip = "50 + (wrap(b * 7, 5) - 2) * 6" + (" + v" if state else "")
    line = {"type": "line", "style": {"stroke-color": "#6a9f2a", "stroke-width": "0.5mm"},
            "points": [[calc(f"2 + b * {96 / (count - 1)}"), 100], [calc(tip), 0]]}
    return {"type": "col", "id": "page", "width": "fill", "height": "fill", "padding": 4, "children": [
        {"type": "shapes", "width": "100%", "height": "100%",
         "children": [{"type": "repeat", "count": count, "as": "b", "children": [line]}]}]}


def shapes_static(n):
    kids = [{"type": "box", "at": [pos(c, C), pos(r, R)], "width": 6, "height": 6, "class": "c"}
            for r, c, R, C in cells(n)]
    kids[0]["class"] = ["c", pick(read("sel", eq=1), "on")]
    return page(shapes(kids))


def exprs_many(n):
    R, C = grid(n)
    return page(shapes([{"type": "box", "at": [pos(c, C), pos(r, R)], "width": 5,
                         "height": calc(f"v * {1 + (r * C + c) % 97 / 100:.2f} + {r % 3}"), "class": "c"}
                        for r in range(R) for c in range(C)]))


def points_expr(n):
    return page(shapes([{"type": "polygon", "points": tri(k, n), "class": "p"} for k in range(n)]))


def hidden_shapes(n):
    return page(shapes([{"type": "polygon", "points": tri(k, n), "class": "p",
                         "hidden": calc(f"cos({round(k * 360 / n, 2)} - yaw) < 0")} for k in range(n)]))


def group_binding(n):
    R, C = grid(n)
    reps = [{"type": "repeat", "count": min(CAP, C - c0), "children": [{
        "type": "box", "at": {"x": calc(f"(i+{c0 + 0.5})*100/{C}"), "y": pos(r, R)}, "width": 5, "height": 5,
        "class": ["d", pick(calc(f"lvl > i + {r * C + c0}"), "c")]}]}
        for r in range(R) for c0 in range(0, C, CAP)]
    return page(shapes(reps, binding={"lvl": calc(f"clamp(floor(v * {n} / 100), 0, {n})")}))


def repeat_binding(n):
    R, C = grid(n)
    reps = [{"type": "repeat", "count": min(CAP, C - c0), "binding": {"h": {"$": "lv"}}, "children": [{
        "type": "box", "at": {"x": calc(f"(i+{c0 + 0.5})*100/{C}"), "y": pos(r, R)}, "width": 4,
        "height": calc("h"), "class": "c"}]} for r in range(R) for c0 in range(0, C, CAP)]
    return page(shapes(reps))


def cond_subtree(n):
    panels, per = 4, n // 4
    return page([{"type": "col", "id": f"p{j}", "width": "fill", "height": "fill", "hidden": read("pg", ne=j),
                  "children": [{"type": "label", "text": f"row {j}.{k}"} for k in range(per - 1)]}
                 for j in range(panels)])


def components(n):
    return {"components": {"meter": {"params": {"label": None}, "root": {"type": "row", "children": [
        {"type": "label", "text": {"param": "label"}},
        {"type": "bar", "grow": 1, "value": {"$": "v", "min": 0, "max": 100}}]}}},
        "root": page([{"type": "meter", "id": f"m{k}", "label": f"M{k}"} for k in range(n)], kind="col",
                     scroll="y")}


def widgets_boxes(n):
    kids = [{"type": "box", "at": [pos(c, C), pos(r, R)], "width": 6, "height": 6, "class": "c"}
            for r, c, R, C in cells(n)]
    kids[0]["class"] = ["c", pick(read("sel", eq=1), "on")]
    return page(kids)


def deep_nesting(n):
    node = {"type": "label", "text": {"$": "v", "min": 0, "max": 100, "step": 1}}
    for _ in range(n - 1):
        node = {"type": "col", "padding": 1, "gap": 0, "children": [
            {"type": "label", "text": {"$": "v", "min": 0, "max": 100, "step": 1}}, node]}
    return page(node)


def while_looks(n):
    return page([{"type": "box", "width": 12, "height": 12, "class": "k"} for _ in range(n)], kind="row",
                wrap=True, gap=1)


def tick_group(n):
    R, C = grid(n)
    return page(shapes([{"type": "box", "at": {"x": pos(c, C), "y": calc(f"{pos(r, R)} + sin(tick * 6 + {c * 10})")},
                         "width": 4, "height": 4, "class": "c"} for r in range(R) for c in range(C)]))


# ---- instruments: each example's own document, from its own generator, varied in size. A pattern that stands for
# a real document is that document (#1660); test_patbench holds them together.
EXAMPLES = ROOT / "lumilang" / "examples"
sys.path.insert(0, str(EXAMPLES))
from _instrument import ring  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

TRAIL_SOLID = ("#2d9a56", "#1f6a3b", "#134425", "#0d3019")   # mixed against the scope by hand: drawn under the rings
TRAIL_FADE = (70, 45, 25, 12)                                 # #3fd476 at these opacities: drawn over them (#1690)


def example(name):
    """lumilang/examples/<name>/generate.py as a module, loaded once."""
    if name not in _EXAMPLES:
        spec = importlib.util.spec_from_file_location(f"example_{name.replace('-', '_')}", EXAMPLES / name / "generate.py")
        _EXAMPLES[name] = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(_EXAMPLES[name])
    return _EXAMPLES[name]


_EXAMPLES = {}


def node(tree, pred):
    """The first node under `tree` that `pred` accepts, depth first."""
    if isinstance(tree, dict) and pred(tree):
        return tree
    for v in (tree.values() if isinstance(tree, dict) else tree if isinstance(tree, list) else ()):
        found = node(v, pred)
        if found:
            return found
    return None


def is_trail(k):
    return k["type"] == "repeat" and k["children"][0]["type"] == "polygon" and "rotate" in k["children"][0]


def is_ring(k):
    return k.get("class") == "ring" and "rotate" not in k


def radar(n, over=False):
    """instrument_radar with n range rings (3 in the example): a field-of-view polygon, a 12-wedge trail and a beam
    turned by `tick`, rings, spokes, a rim, marks, and blips that flare as the beam passes and dim after. `over`: the
    trail fades by opacity over the rings and spokes, which `cache` then holds (#1690, UI-94); else it is drawn under
    them in solid colours, and a cache would hold only the field of view, a loss."""
    ex = example("instrument_radar")
    d = ex.build_doc()
    scope = node(d["root"], lambda x: x.get("id") == "scope")
    cover, kids = scope["children"][0], scope["children"][1:]
    trail = next(filter(is_trail, kids))
    moving = [k for k in kids if k is not trail and "g.uptime" in json.dumps(k)]   # the beam and the blips
    static = [sh for k in range(1, n + 1) for sh in ring(ex.R * k / (n + 1), "ring")]
    static += [k for k in kids if k is not trail and k not in moving and not is_ring(k)]
    scope["children"] = [cover, *static, trail, *moving] if over else [cover, trail, *static, *moving]
    if over:
        scope["cache"] = True
    fade = {f"trail{index}": {"fill-color": "#3fd476", "opacity": opacity} for index, opacity in enumerate(TRAIL_FADE)}
    d["classes"].update(fade if over else {f"trail{index}": {"fill-color": colour} for index, colour in enumerate(TRAIL_SOLID)})
    return d


def radar_state(n):
    return dict(example("instrument_radar").STATE)


def moved(name, then):
    """What an example's later state changes against its STATE."""
    ex = example(name)
    return {k: v for k, v in getattr(ex, then).items() if ex.STATE.get(k) != v}


def attitude(n):
    """instrument_attitude (n = its 8 rungs): the dial on eased `pitch` and `roll` under its masks, bezel and roll
    scale, far rungs hidden, a levelling column beside it."""
    return example("instrument_attitude").build_doc()


def cockpit(n):
    """flight_controls' stick (n = the dial's 8 rungs): the attitude dial with no ease and no hidden rungs, flown
    by a finger writing `pitch` and `roll` (a drag that springs back), and its two readouts."""
    d = example("flight_controls").build_doc()
    return {"classes": d["classes"], "root": page(node(d["root"], lambda x: x.get("id") == "stick"))}


def needle_gauge(n):
    """clock-face's dial n times (once in the example): 12 ticks under three needles bound to state, all `line`
    nodes over one box; a patch moves the first dial's second hand."""
    d = example("clock-face").build_doc()
    box = d["root"]["children"][0]
    if n > 1:
        boxes = [json.loads(json.dumps(box).replace('"$": "', f'"$": "{k}_').replace('"id": "', f'"id": "{k}_'))
                 if k else box for k in range(n)]
        d["root"]["children"] = [{"type": "row", "wrap": True, "gap": "1mm", "children": boxes}]
    return d


def needle_state(n):
    st = example("clock-face").STATE
    return {f"{k}_{key}" if k else key: v for k in range(n) for key, v in st.items()}


def labels(n):
    return page([{"type": "label", "text": {"$": f"t{k}", "min": 0, "max": 100, "step": 1}} for k in range(n)],
                kind="row", wrap=True, gap=2)


def press_track(n):
    """A history scrub (UI-91): n bars, the one under the finger lit, a cursor, a header lit by `pressed`; and a
    joystick springing to centre, its knob placed by `at`. The touching patch is what a finger writes: the hour, the
    flag, the stick's two keys and the slide's `past`."""
    R = -(-n // CAP)
    bars = [{"type": "repeat", "count": min(CAP, n - r * CAP), "children": [{
        "type": "box", "at": {"x": calc(f"(i+{r * CAP + 0.5})*100/{n}"), "y": 50}, "width": 2,
        "height": calc("20 + (i * 7) % 60"), "class": ["d", pick(calc(f"i + {r * CAP} == hr"), "c")]}]}
        for r in range(R)]
    look = {"while": [{"state": read("down", eq=1), "color": "accent"}]}
    return page([{"type": "label", "text": {"$": "hr", "min": 0, "max": n - 1, "step": 1}, "style": look},
                 {"type": "box", "width": "fill", "height": "fill", "padding": 0,
                  "drag": {"x": {"set": "hr", "min": 0, "max": n - 1, "step": 1}, "start": "press",
                           "pressed": "down", "release": "restore"},
                  "children": [shapes(bars), {"type": "box", "width": 2, "height": "fill", "class": "c",
                                              "at": {"x": calc(f"(hr + 0.5) * 100 / {n}"), "y": 50}}]},
                 {"type": "box", "width": 60, "height": 60, "padding": 0, "on": {"threshold": "go"},
                  "drag": {"x": {"set": "jx", "min": -50, "max": 50, "rest": 0, "threshold": 40},
                           "y": {"set": "jy", "min": -50, "max": 50, "rest": 0},
                           "start": "press", "past": "past", "release": "spring"},
                  "children": [{"type": "box", "width": 12, "height": 12, "class": "k",
                                "style": {"while": [{"state": read("past", eq=1), "background-color": "accent"}]},
                                "at": {"x": calc("50 + jx"), "y": calc("50 + jy")}}]}],
                kind="col")


def scene3d_plan(count):
    """NeonPlan's overview in miniature: `count` solids and faces on a 14 x 10 floor plan, a third shaded walls
    (cuboids), the rest floor tiles and wall panels (faces), at most 1000 to a scene and the scenes stacked as
    NeonPlan's floors are, under its camera. A yaw step turns every scene: a drag's patch, sort, seams and repaint."""
    cells = -(-count // 3)
    side = max(1, math.ceil(math.sqrt(cells)))
    width, depth = 14 / side, 10 / side
    items = []
    for cell in range(cells):
        left, near = (cell % side) * width, (cell // side) * depth
        wall = {"type": "cuboid", "class": "wa", "position": [round(left + width / 2, 3), round(near + 0.05 * depth, 3), 0],
                "size": [round(width * 0.9, 3), round(depth * 0.1, 3), round(depth * 0.8, 3)]}
        x, y, x2, y2, mid = (round(value, 3) for value in (left, near, left + width, near + depth, near + depth / 2))
        items += [wall,
                  {"type": "face", "class": "fl", "points": [[x, y, 0], [x2, y, 0], [x2, y2, 0], [x, y2, 0]]},
                  {"type": "face", "class": "pn", "points": [[x, mid, 0], [x, mid, round(depth / 2, 3)],
                                                             [x, y2, round(depth / 2, 3)], [x, y2, 0]]}]
    items = items[:count]
    camera = {"angle": calc("yaw + 34.38"), "pitch": 41.3, "scale": [3.41, 5.12], "at": [50, 50],
              "position": [-6.8, -4.6, -3.44], "levels": [-0.18, 0.18, 0.45, 0.72]}
    scenes = [shapes(items[first:first + 1000], camera=camera, id=f"scene{first // 1000}")
              for first in range(0, count, 1000)]
    ramp = {f"wa{step}": {"fill-color": colour}
            for step, colour in enumerate(("#324b7d", "#3b5893", "#4263a5", "#486cb4", "#4c72be"))}
    return {"root": page(scenes), "classes": {**CLASSES, **ramp, "fl": {"fill-color": "#d8e4ec"}, "pn": {"fill-color": "#3b62b1"}}}


SHAPE_SIZES = (64, 256, 1024)
WIDGET_SIZES = (16, 64, 128)
# name: (builder, sizes, state(n), touching patch, unrelated patch, where the pattern lives in real documents)
PATTERNS = {
    "run_written": (run_written, SHAPE_SIZES, lambda n: {"cell": 6}, {"cell": 4},
                    "kusama_house 959 shapes in written-out runs, lichtenstein_house 485, monet_house 361, klimt_house 255"),
    "run_flat": (run_flat, SHAPE_SIZES, lambda n: {"cell": 6}, {"cell": 4},
                 "room_pixel 16 repeats, heatpump_house 14, energy_house 10; lichtenstein after the #1603 note"),
    "run_nested": (run_nested, SHAPE_SIZES, lambda n: {"cell": 6}, {"cell": 4},
                   "nest candidates: lichtenstein_house's 395-shape grid, kusama_house, monet_house (nestmeas)"),
    "repeat_lines": (repeat_lines, (32, 127, 255), lambda lines: {}, {},
                     "#3297's repeat of n near-identical lines with literal points: the re-measurement's `rep` document; meadow_cats_clock's 14 blades"),
    "repeat_lines_state": (lambda lines: repeat_lines(lines, True), (32, 127, 255), lambda lines: {"v": 0}, {"v": 10},
                           "the same lines with the tip reading state `v`: the re-measurement's `repx` document"),
    "shapes_static": (shapes_static, SHAPE_SIZES, lambda n: {"sel": 0}, {"sel": 1},
                      "kusama_house 515 shapes in one group, perspective_house 462, lichtenstein_house 395, lowpoly_house 333"),
    "exprs_many": (exprs_many, SHAPE_SIZES, lambda n: {"v": 6}, {"v": 4},
                   "voxel_house 315 state-reading shape expressions, kusama_house 225, turntable_house 193"),
    "points_expr": (points_expr, (16, 64, 256), lambda n: {"yaw": 0}, {"yaw": 10},
                    "turntable_house 386 polygons and lines with point expressions on yaw; excavator 8"),
    "hidden_shapes": (hidden_shapes, (16, 64, 256), lambda n: {"yaw": 0}, {"yaw": 10},
                      "kusama_house 446 state-hidden shapes, turntable_house 277 (backface), diorama_house 272"),
    "group_binding": (group_binding, SHAPE_SIZES, lambda n: {"v": 40}, {"v": 60},
                      "heatpump_house 10 group bindings, energy_house 8, audio_mixer 2 (meters)"),
    "repeat_binding": (repeat_binding, SHAPE_SIZES, lambda n: {"lv": [4 + k % 5 for k in range(CAP)]},
                       {"lv": [6 - k % 3 for k in range(CAP)]},
                       "ha_widgets_weather 3, ha_widgets_history 3, watch-launcher, sunburst, pages_*"),
    "cond_subtree": (cond_subtree, WIDGET_SIZES, lambda n: {"pg": 0}, {"pg": 1},
                     "tapestry_house 41 state-hidden subtrees, turntable_house 30 (view), lowpoly_house 27, ha_widgets_settings 2"),
    "components": (components, (8, 16, 32), lambda n: {f"m{k}.v": 40 for k in range(n)}, {"m0.v": 60},
                   "pages_sonos 19 instances, ha_widgets_readings 14, ha_widgets 14, sonos_mixer 13, audio_mixer 10"),
    "widgets_boxes": (widgets_boxes, WIDGET_SIZES, lambda n: {"sel": 0}, {"sel": 1},
                      "tapestry_house 156 widgets, turntable_house 139, castle_house 137; 311 decor widgets in 45 documents"),
    "deep_nesting": (deep_nesting, (4, 8, 13), lambda n: {"v": 40}, {"v": 60},
                     "probe-ticks 13 levels (research), b3/b4-classic 7, monet_house 7, pages_sheet 7"),
    "while_looks": (while_looks, WIDGET_SIZES, lambda n: {"on": 0}, {"on": 1},
                    "ha_widgets_keys 16 looks, ha_widgets_tall 15, ha_widgets_media 15, pages_sonos 15"),
    "tick_group": (tick_group, (16, 64, 256), lambda n: {}, {},
                   "heatpump_house 12 tick groups, voxel_house 9 (34.6 M Ir a frame), energy_house 8"),
    "radar_sweep": (radar, (3, 6, 12), radar_state, moved("instrument_radar", "MOVED"),
                    "instrument_radar (3 rings): a tick-turned trail under rings, spokes and marks, blips that flare"),
    "radar_sweep_over": (lambda n: radar(n, over=True), (3, 6, 12), radar_state, moved("instrument_radar", "MOVED"),
                         "instrument_radar with #1690's trail fading by opacity over the rings"),
    "attitude_dial": (attitude, (8,), lambda n: dict(example("instrument_attitude").STATE),
                      moved("instrument_attitude", "CHOCKED"),
                      "instrument_attitude: a horizon pitched and rolled under masks, bezel and roll scale"),
    "cockpit_dial": (cockpit, (8,), lambda n: {"pitch": 0, "roll": 0, "stick_dn": 0},
                     {"pitch": 7, "roll": -18, "stick_dn": 1},
                     "flight_controls' stick: the attitude dial a finger flies, no ease"),
    "needle_gauge": (needle_gauge, (1, 4), needle_state, {"sec_n": 55},
                     "clock-face (12 ticks, 3 needles); espresso's and heatpump's needles over ticks"),
    "press_track": (press_track, (16, 64, 256), lambda n: {"hr": -1, "down": 0, "jx": 0, "jy": 0, "past": 0},
                    {"hr": 8, "down": 1, "jx": 45, "jy": -20, "past": 1},
                    "ha_widgets_history 16 bars scrubbed by `hour`; lumilang/examples/press_track"),
    "scene3d_plan": (scene3d_plan, (100, 1000, 3000), lambda count: {"yaw": 30}, {"yaw": 31},
                     "neonplan_spike-3d overview 1166 solids and faces in 3 stacked scenes; turntable_house_3d 80"),
    "labels": (labels, WIDGET_SIZES, lambda n: {f"t{k}": k for k in range(n)}, {"t0": 99},
               "heatpump 25 bound labels, diorama_house 23, voxel_house 21, turntable_house 21, ha_widgets_weather 11"),
}
NEEDS = {"run_nested": "nested repeat (`as`), lab nestship; skipped until main renders it"}


def cases():
    return [(f"{p}@{n}", p, n) for p, spec in PATTERNS.items() for n in spec[1]]


def doc_of(pattern, n):
    body = PATTERNS[pattern][0](n)
    d = {"lumilang": 1, "id": f"pb_{pattern}_{n}", "classes": CLASSES}
    d.update(body if "root" in body else {"root": body}, id=d["id"])   # an example's own id is not the case's
    return d


def states_of(pattern, n):
    st = dict(PATTERNS[pattern][2](n), other=0)
    touch = dict(st, **PATTERNS[pattern][3])
    if touch == st:                     # tick_group: nothing to touch but time; patch `other` both ways
        touch = dict(st, other=2)
    return st, touch, dict(st, other=1)


def gen(out):
    out = Path(out)
    sys.path.insert(0, str(ROOT / "lumilang"))
    import libdoc
    out.mkdir(parents=True, exist_ok=True)
    for case, p, n in cases():
        stem = case.replace("@", "_")
        st, touch, unrel = states_of(p, n)
        document = out / f"{stem}.lumi.json"
        document.write_text(json.dumps(doc_of(p, n), separators=(",", ":")) + "\n")
        document.write_text(libdoc.resolved_text(document))   # a line's ticks and needle reach a panel lowered
        for tag, s in (("state", st), ("touch", touch), ("unrel", unrel)):
            (out / f"{stem}.{tag}.json").write_text(json.dumps(s, sort_keys=True) + "\n")
    return out


# ---------------------------------------------------------------- measuring

def rendercost(tree):
    spec = importlib.util.spec_from_file_location("rendercost_" + str(abs(hash(str(tree)))),
                                                  Path(tree) / "tools" / "rendercost.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def validity(rc, docdir, case):
    """`ok` when this tree's renderer builds every node the case states; a case whose feature
    this tree lacks is `skipped`, any other ignored or unknown node `invalid` (a generator bug)."""
    stem = Path(docdir) / case.replace("@", "_")
    r = subprocess.run([str(rc.BUILD / "wasmrun"), "--dir", str(rc.ROOT), "--dir", str(rc.BUILD), "--",
                        str(rc.BUILD / "render.wasm"), "--doc", f"{stem}.lumi.json", "--size", SIZE, "--no-tree",
                        "--state", Path(f"{stem}.state.json").read_text()], capture_output=True, text=True, env=rc.ENV)
    if r.returncode:
        return "failed"
    m = re.search(r"^@@LUMILANG (\{.*\})$", r.stdout, re.M)
    rep = json.loads(m.group(1)) if m else {}
    if rep.get("ok") and not rep.get("ignored_props") and not rep.get("unknown_types"):
        return "ok"
    return "skipped" if case.split("@")[0] in NEEDS else "invalid"


def args_for(st, again):
    return ["--size", SIZE, "--dpi", "150", "--partial", "--no-tree",
            "--state", json.dumps(st), "--again-state", json.dumps(again)]


def instr(prefix, ph, out, patch_only=False):
    if patch_only:
        out[f"{prefix}_patch_unrel"] = int(ph.get("patch", 0)) + int(ph.get("settle", 0))
        return
    for k in ("parse", "build", "draw"):
        out[f"{prefix}_{k}"] = int(ph[k])
    out[f"{prefix}_patch"] = int(ph.get("patch", 0)) + int(ph.get("settle", 0))
    out[f"{prefix}_steady"] = int(round(ph.get("steady_per_frame", 0)))


def measure(rc, docdir, case, tier):
    stem = Path(docdir) / case.replace("@", "_")
    doc = Path(f"{stem}.lumi.json")
    st, touch, unrel = (json.loads(Path(f"{stem}.{t}.json").read_text()) for t in ("state", "touch", "unrel"))
    a = argparse.Namespace(frames=FRAMES, reps=1)
    out = {}
    if tier == "wamr":
        w = rc.tier_wamr(doc, args_for(st, touch), a)
        out.update(heap_tree=w["parse"]["heap_live"], heap_live=w["end"]["heap_live"],
                   heap_peak=w["end"]["heap_peak"], pool_build=w["build"]["pool_used"],
                   pool_peak=w["end"]["pool_max"], widgets=w["records"], nodes=w["nodes"],
                   rebuilt=int(bool(w.get("patch_rebuilt"))))
        return out
    pre = {"callgrind": "ir", "meter": "wi"}[tier]
    fn = {"callgrind": rc.tier_callgrind, "meter": rc.tier_meter}[tier]
    instr(pre, fn(doc, args_for(st, touch), a), out)
    instr(pre, fn(doc, args_for(st, unrel), a), out, patch_only=True)
    return out


def built(rc, tiers):
    for need in [rc.BUILD / "render.wasm", rc.BUILD / "wasmrun"] + ([rc.NATIVE] if "callgrind" in tiers else []):
        if not need.exists():
            raise SystemExit(f"patbench: no {need}, so nothing can be timed. Run "
                             "`python3 tools/wasmsim/wasmsim.py build` in that tree.")


def run_suite(names=None, tiers=TIERS, jobs=4, tree=ROOT, log=print):
    rc = rendercost(tree)
    built(rc, tiers)
    todo = [c for c, p, _ in cases() if not names or {c, p} & set(names)]
    with tempfile.TemporaryDirectory(prefix="patbench-") as tmp:
        return measure_all(rc, gen(tmp), todo, tiers, jobs, log)


def measure_all(rc, docdir, todo, tiers, jobs, log):
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        valid = dict(zip(todo, pool.map(lambda c: validity(rc, docdir, c), todo)))
    skip = {c for c, v in valid.items() if v != "ok"}
    if "meter" in tiers:
        rc.metered_module()             # once, before the pool races to write it
    res = {t: {c: {"status": valid[c]} for c in skip} for t in tiers}
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        futs = {pool.submit(measure, rc, docdir, c, t): (c, t) for c in todo if c not in skip for t in tiers}
        for f in concurrent.futures.as_completed(futs):
            c, t = futs[f]
            try:
                res[t][c] = dict(status="ok", **f.result())
            except SystemExit as e:     # rendercost stops on a failed render; that is a row, not an abort
                res[t][c] = {"status": "failed", "why": str(e)[-300:]}
            log(json.dumps({"case": c, "tier": t, **res[t][c]}), flush=True)
    return res


# ---------------------------------------------------------------- record and check

def git(*a, tree=ROOT):
    return subprocess.run(["git", *a], cwd=tree, capture_output=True, text=True, check=True).stdout.strip()


def meta(tree=ROOT, pr=""):
    sha, date, subj = git("log", "-1", "--format=%h%x00%cI%x00%s", "--abbrev=12", tree=tree).split("\0")
    own = re.search(r"\(#(\d+)\)\s*$", subj)
    return {"commit": sha, "commit_date": date, "subject": subj, "pr": pr or (own.group(1) if own else "")}


def metric_names():
    ins = ["parse", "build", "draw", "patch", "patch_unrel", "steady"]
    return ([f"ir_{m}" for m in ins] + [f"wi_{m}" for m in ins] +
            ["heap_tree", "heap_live", "heap_peak", "pool_build", "pool_peak", "widgets", "nodes", "rebuilt"])


COLUMNS = ["commit", "commit_date", "subject", "pr", "tier", "case", "status"] + metric_names() + ["tool_version"]


def append_history(res, m, path=HISTORY):
    """Rows go at the end, in case order; the file is never read back and re-sorted (#1606)."""
    new = not path.exists()
    with open(path, "a", newline="") as f:
        w = csv.DictWriter(f, COLUMNS, extrasaction="ignore")
        if new:
            w.writeheader()
        for t in sorted(res):
            for c, _, _ in cases():
                if c in res[t]:
                    w.writerow({**m, "tier": t, "case": c, "tool_version": VERSION, **res[t][c]})


def kind(metric):
    if metric.startswith(("ir_", "wi_")):
        return "ir"
    if metric.startswith(("heap_", "pool_")):
        return "bytes"
    return "count"


def over(metric, base, now):
    """How far `now` is past `base` beyond the tolerance, signed; 0 inside it."""
    d = now - base
    if kind(metric) == "count":
        return d
    if kind(metric) == "ir":
        lim = abs(base) * TOL["ir"]
    else:
        rel, ab = TOL["bytes"]
        lim = max(ab, abs(base) * rel)
    return d if abs(d) > lim else 0


def compare(base, res):
    """Rows of (tier, case, metric, base, now, verdict); verdict is ok / regressed / improved / missing / skipped."""
    rows = []
    for t, cs in res.items():
        for c, now in cs.items():
            b = base.get(t, {}).get(c)
            if not b or (b.get("status") != "ok" and now.get("status") == "ok"):
                rows.append((t, c, "status", b.get("status") if b else "-", now.get("status"), "new"))
                continue
            if now.get("status") != "ok":
                rows.append((t, c, "status", b.get("status"), now.get("status"), now.get("status")))
                continue
            for m in metric_names():
                if m in b and m in now:
                    o = over(m, b[m], now[m])
                    rows.append((t, c, m, b[m], now[m], "ok" if not o else ("regressed" if o > 0 else "improved")))
    return rows


def fmt(v):
    return f"{v:,}" if isinstance(v, int) else str(v)


def report(rows, all_rows=False):
    lines = []
    for t, c, m, b, n, v in rows:
        if v in ("ok", "skipped") and not all_rows:
            continue
        d = n - b if isinstance(b, int) and isinstance(n, int) else None
        pct = f" ({d / b:+.1%})" if d is not None and b else ""
        lines.append(f"{v:9} {t:9} {c:20} {m:16} {fmt(b):>14} -> {fmt(n):>14}" +
                     (f"  {d:+,}{pct}" if d is not None else ""))
    return lines


def load_baseline(path=BASELINE):
    return json.loads(path.read_text()) if path.exists() else {"cases": {}}


def cmd_check(a):
    base = load_baseline()
    res = run_suite(a.cases, a.tiers.split(","), a.jobs, Path(a.tree), log=lambda *x, **k: None)
    rows = compare(base["cases"], res)
    for line in report(rows, a.all):
        print(line)
    bad = [r for r in rows if r[5] in ("regressed", "failed")]
    print(f"patbench: {len(rows)} figures, {len(bad)} past tolerance (Ir/wasm instr {TOL['ir']:.0%}, bytes "
          f"max({TOL['bytes'][1]} B, {TOL['bytes'][0]:.1%}), counts exact), baseline {base.get('commit', '-')}")
    if a.json:
        Path(a.json).write_text(json.dumps({"rows": rows, "res": res}, indent=1))
    if bad and a.strict:
        return 1
    if bad:
        print("::warning::patbench: a pattern costs more than its baseline (warn-only; MEA-5)")
    return 0


def cmd_record(a):
    if a.from_run:                      # a `run --json` file: its own tree's commit, measured already
        got = json.loads(Path(a.from_run).read_text())
        res, m = got["res"], dict(got["meta"], pr=a.pr or got["meta"].get("pr", ""))
    else:
        res, m = run_suite(a.cases, a.tiers.split(","), a.jobs), meta(pr=a.pr or "")
    append_history(res, m)
    if a.baseline:
        base = load_baseline()
        cs = base.get("cases", {})
        for t, r in res.items():
            cs.setdefault(t, {}).update(r)
        base = {"tool_version": VERSION, "commit": m["commit"], "size": SIZE, "frames": FRAMES,
                "tolerance": TOL, "cases": cs}
        BASELINE.write_text(json.dumps(base, indent=1, sort_keys=True) + "\n")
    print(f"patbench: {sum(len(r) for r in res.values())} rows appended to {HISTORY.name}"
          + (", baseline rewritten" if a.baseline else ""))
    return 0


def cmd_run(a):
    res = run_suite(a.cases, a.tiers.split(","), a.jobs, Path(a.tree))
    if a.json:
        Path(a.json).write_text(json.dumps({"meta": meta(Path(a.tree)), "res": res}, indent=1, sort_keys=True))
    return 0


def cmd_table(a):
    """The baseline (or a run's --json) as one markdown row per case."""
    cs = json.loads(Path(a.json).read_text())["res"] if a.json else load_baseline()["cases"]
    cols = [("callgrind", m) for m in ("ir_parse", "ir_build", "ir_draw", "ir_patch", "ir_patch_unrel", "ir_steady")] + \
           [("wamr", m) for m in ("heap_peak", "pool_peak", "widgets", "rebuilt")]
    print("| case | " + " | ".join(m for _, m in cols) + " |\n" + "|---" * (len(cols) + 1) + "|")
    for c, _, _ in cases():
        row = [cs.get(t, {}).get(c, {}) for t, _ in cols]
        if any(r.get("status") != "ok" for r in row):
            print(f"| {c} | " + " | ".join({r.get('status', '-') for r in row}) + " |")
            continue
        print(f"| {c} | " + " | ".join(fmt(r[m]) for r, (_, m) in zip(row, cols)) + " |")
    return 0


def cmd_list(a):
    for p, spec in PATTERNS.items():
        print(f"{p:15} {'/'.join(map(str, spec[1])):12} {spec[4]}" + (f"  [needs {NEEDS[p]}]" if p in NEEDS else ""))
    return 0


def cmd_mine(a):
    sys.path.insert(0, str(ROOT / "lumilang"))
    import libdoc
    with tempfile.TemporaryDirectory() as tmp:
        docs = libdoc.resolved_paths(a.docs, tmp) if hasattr(libdoc, "resolved_paths") else a.docs
        rows = {}
        for f in docs or a.docs:
            d = json.loads(Path(f).read_text())
            if isinstance(d, dict) and "root" in d:
                rows[Path(f).name.replace(".lumi.json", "")] = mine(d)
    for k in MINED:
        top = sorted(((r[k], f) for f, r in rows.items() if r[k]), reverse=True)
        print(f"{k:22} {len(top):3} docs  " + ", ".join(f"{f} {v}" for v, f in top[:6]))
    return 0


MINED = ["written_run_shapes", "repeats", "nested_repeat", "repeat_binding", "max_shapes_in_group", "group_binding",
         "state_exprs_in_shapes", "point_expr_shapes", "hidden_shape", "hidden_subtree", "component_instances",
         "widgets", "max_depth", "while", "bound_labels", "tick_group"]


def reads(v):
    s = json.dumps(v)
    return '"$"' in s or '"expr"' in s


def written_runs(kids):
    """Shapes in runs of four or more like siblings that differ only in a literal `at`."""
    sib, run, n = [k for k in kids if isinstance(k, dict)], 1, 0
    for x, y in zip(sib, sib[1:]):
        like = x.get("type") == y.get("type") and set(x) == set(y) and "at" in x and x["at"] != y["at"]
        run = run + 1 if like and not reads(x["at"]) else 1
        n += 4 if run == 4 else (run > 4)
    return n


def count_group(c, n, kids):
    c["max_shapes_in_group"] = max(c["max_shapes_in_group"], sum(
        k.get("count", 1) * max(1, len(k.get("children", []))) if k.get("type") == "repeat" else 1
        for k in kids if isinstance(k, dict)))
    c["group_binding"] += "binding" in n
    c["tick_group"] += any(w in json.dumps(n) for w in ("g.uptime", "tick"))


def count_node(c, n, t, in_shapes, in_rep):
    c["bound_labels"] += t == "label" and isinstance(n.get("text"), dict) and reads(n["text"])
    c["point_expr_shapes"] += t in ("polygon", "line") and reads(n.get("points", []))
    c["while"] += "while" in n or "while" in (n.get("style") or {})
    if t == "repeat":
        c["repeats"] += 1
        c["nested_repeat"] += in_rep
        c["repeat_binding"] += "binding" in n
    if "hidden" in n and reads(n["hidden"]) and (in_shapes or n.get("children")):
        c["hidden_shape" if in_shapes else "hidden_subtree"] += 1
    if in_shapes:
        c["state_exprs_in_shapes"] += sum(k in n and reads(n[k]) for k in ("at", "width", "height", "class", "rotate"))


def mine(doc):
    """How often each pattern occurs in one document (components counted once per instance)."""
    c = dict.fromkeys(MINED, 0)
    comps = set(doc.get("components") or {})

    def walk(n, depth, in_shapes, in_rep):
        if isinstance(n, list):
            for x in n:
                walk(x, depth, in_shapes, in_rep)
            return
        if not isinstance(n, dict):
            return
        t, kids = n.get("type"), n.get("children") or []
        c["component_instances"] += t in comps
        if t == "shapes":
            count_group(c, n, kids)
        widget = bool(t) and not in_shapes and t not in ("repeat", "spacer") and t not in comps
        if widget:
            c["widgets"] += 1
            c["max_depth"] = max(c["max_depth"], depth)
        count_node(c, n, t, in_shapes, in_rep)
        c["written_run_shapes"] += written_runs(kids)
        walk(kids, depth + widget, in_shapes or t == "shapes", in_rep or t == "repeat")

    walk(doc.get("root"), 0, False, False)
    for comp in comps:
        walk((doc["components"][comp] or {}).get("root"), 0, False, False)
    c["while"] += sum(isinstance(v, dict) and "while" in v for v in (doc.get("classes") or {}).values())
    return c


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("gen")
    g.add_argument("out")
    sub.add_parser("list")
    tb = sub.add_parser("table")
    tb.add_argument("--json", help="a `run --json` file instead of the baseline")
    mi = sub.add_parser("mine")
    mi.add_argument("docs", nargs="+")
    for name in ("run", "check", "record"):
        s = sub.add_parser(name)
        s.add_argument("cases", nargs="*", help="case (pattern@n) or pattern names; all by default")
        s.add_argument("--tiers", default=",".join(TIERS))
        s.add_argument("-j", "--jobs", type=int, default=int(os.environ.get("HOST_JOBS", 4)))
        s.add_argument("--json")
        if name in ("run", "check"):
            s.add_argument("--tree", default=str(ROOT), help="measure the binaries built in this checkout")
        if name == "check":
            s.add_argument("--strict", action="store_true", help="exit 1 on a figure past tolerance")
            s.add_argument("--all", action="store_true", help="print every figure, not only those past tolerance")
        if name == "record":
            s.add_argument("--baseline", action="store_true")
            s.add_argument("--pr")
            s.add_argument("--from", dest="from_run", help="record a `run --json` file instead of measuring")
    a = ap.parse_args(argv)
    if a.cmd == "gen":
        print(gen(a.out))
        return 0
    return {"table": cmd_table, "list": cmd_list, "mine": cmd_mine, "run": cmd_run, "check": cmd_check, "record": cmd_record}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
