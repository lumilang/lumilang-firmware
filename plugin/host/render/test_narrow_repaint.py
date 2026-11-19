"""@req UI-92 @req DEV-3 - a change repaints what it changes: moved edges, moved boxes, a swapped paint; nothing it left is stale.

    python3 plugin/host/render/test_narrow_repaint.py [CASE ...]

Each case's document is patched step by step (render_test_util.patch_step()): the renderer's own full redraw
(`--inval`) must find no pixel the partial frames missed, the patched glass must equal the new state built fresh,
and a step with a bound must stay within it, which the whole-area repaint before UI-92 broke. Named cases run alone.

  lines    line_repaint() invalidates what the moved edges sweep (a fill's flat sweep is nothing), never the line's
           whole bounds, and lines far apart stay apart: a level fill in a clipped pane, a meniscus, a stroke and an
           outlined triangle each move a point (126 k px before, about 40 k after).
  boxes    a plain box changes only from each moved edge to where it went (tree_moved_inv, and a `shapes` box the
           same): bars that grow, boxes that slide, rounded, bordered, outlined and graded (28,710 px before, 7,107).
  rails    a slider fill from 1 % to 60 % wide, as a box and a `shapes` box: a width that changes the clamp on its
           corner radius repaints the corners of the edge that held too.
  classes  a pick that only swaps paint a class the node always has also states is repainted in place (LUMIP_REPAINT):
           a chip in a hugging tile under a grid, whose pick rebuilt the grid (23,040 px before, 4,608); a pick that
           changes a corner, not paint, still rebuilds, and still draws.
  colours  a pick that sets a text colour no class the node always has sets (a contact chip going `on-accent` when
           open) beside a list is repainted in place too, and put back to the theme's text colour when it closes (#3016).
  boxes2   a pick that moves a box's border width a class the node always has states, or names one font in every branch
           (an alarm tag, a heading whose colour follows a direction) is repainted in place too, its box laid out again.
  lists    a value beside an `each`, and the list's own array growing, shrinking, emptying or changing an item: the
           value is patched, the list's rows realised again where it stands, a hugging list too; no screen rebuild.
           A list shrunk and grown back on one tree shows the rows it parked again (`--then-state`).
  trend    a state that changes another key adds a sample the trace already holds: a flat trace repaints nothing (the
           network screen's trend, its whole 91 k px box on every message before).
  runs     a `shapes` group a patch shows or hides, holding repeats stored once as templates (boxes in even steps, ticks
           and closed polygons turned by their index, bars sized by a bound value, boxes lit by a class condition), repaints every instance, not the template's first alone; templates reading a key in
           their `hidden`, `at` or `rotate` repaint the instances it changes, and nothing is stale.
  bars     a scroller's last card, below the fold, shrinks and grows back: the bar's length follows what the scroller
           spans, so its old pixels repaint where nothing in view changed (tree_bar_invalidate).
"""
import json
import re
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, patch_step, render_at, step_verdict, verdicts  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, pick, read  # noqa: E402

W, H = 480, 320
LEVEL, GROW, AT = calc("100 - v"), calc("v * 1%"), calc("v")
FILL = {"type": "polygon", "width": "100%", "height": "100%", "at": [50, 50]}
LINES = {"lumilang": 1, "id": "moved_edges",
         "classes": {"rim": {"stroke-color": "fg", "stroke-width": 3},
                     "pane": {"border-radius": "4mm", "clip": True, "background-color": "surface-2"}},
         "root": {"type": "row", "width": "fill", "height": "fill", "gap": "2mm", "children": [
             {"type": "box", "class": "pane", "width": "18mm", "height": "fill", "children": [
                 dict(FILL, style={"fill-color": "accent"}, points=[[0, 100], [0, LEVEL], [100, LEVEL], [100, 100]])]},
             {"type": "box", "width": "18mm", "height": "fill", "children": [
                 dict(FILL, style={"fill-color": "heat"},
                      points=[[0, 100], [0, 40], [30, 45], [50, AT], [70, 45], [100, 40], [100, 100]])]},
             {"type": "box", "width": "18mm", "height": "fill", "children": [
                 dict(FILL, type="line", **{"class": "rim"}, points=[[10, 10], [50, AT], [90, 20], [60, 90]])]},
             {"type": "box", "width": "18mm", "height": "fill", "children": [
                 dict(FILL, **{"class": "rim"}, style={"fill-color": "cool"}, points=[[10, 90], [AT, 10], [90, 90]])]}]}}
BOXES = {"lumilang": 1, "id": "box_moved_edges",
         "classes": {"bar": {"background-color": "accent", "border-radius": "2mm", "border-width": 2, "border-color": "fg"},
                     "rim": {"background-color": "heat", "outline_width": 3, "outline_color": "cool"},
                     "fade": {"background-color": "surface-2", "gradient-to": "light"}},
         "root": {"type": "row", "width": "fill", "height": "fill", "gap": "2mm", "children": [
             {"type": "box", "width": "16mm", "height": "fill", "children": [
                 {"type": "box", "class": "bar", "width": "100%", "height": GROW, "at": [50, 100]}]},
             {"type": "box", "width": "16mm", "height": "fill", "children": [
                 {"type": "box", "class": "rim", "width": "60%", "height": "10mm", "at": [50, AT]}]},
             {"type": "shapes", "width": "30mm", "height": "fill", "children": [
                 {"type": "box", "class": "fade", "width": "80%", "height": GROW, "at": [50, 0],
                  "style": {"border-radius": "3mm"}},
                 {"type": "box", "class": "bar", "width": "40%", "height": "8%", "at": [50, AT]}]}]}}
# A slider's fill narrower than its corners: their radius is clamped to half its width, so a resize reshapes the
# corners on the edge that held too (HA's rail; a fill grown from 1 % kept square left corners on glass).
RAIL = {"type": "box", "width": "60mm", "height": "9mm", "style": {"background-color": "surface-2", "border-radius": "2mm"},
        "children": [{"type": "box", "class": "bar", "height": "fill", "width": GROW, "style": {"border-width": 0}}]}
RAILS = {"lumilang": 1, "id": "rail_corners", "classes": BOXES["classes"],
         "root": {"type": "col", "width": "fill", "height": "fill", "gap": "2mm", "children": [
             RAIL, {"type": "shapes", "width": "60mm", "height": "9mm", "children": [
                 {"type": "box", "class": "bar", "height": "100%", "width": GROW, "at": [0, 50],
                  "style": {"border-width": 0}}]}]}}
TONE = [pick(read("tone", eq=1), "warm"), pick(read("tone", eq=2), "cold")]   # a tone above 0 is one of the two
TILE = {"type": "row", "height": "hug", "gap": "1mm", "children": [
    {"type": "col", "class": ["chip", *TONE], "children": [
        {"type": "label", "text": "A", "class": ["glyph", pick(read("tone", gt=0), "lit")]}]},
    {"type": "box", "class": ["chip", pick(read("round", eq=1), "pill")]},
    {"type": "label", "text": read("note")}]}
CLASSES = {"lumilang": 1, "id": "class_repaint",
           "classes": {"chip": {"background-color": "surface-2", "border-radius": "2mm", "width": "8mm", "height": "8mm"},
                       "warm": {"background-color": "heat"}, "cold": {"background-color": "cool"},
                       "glyph": {"color": "muted"}, "lit": {"color": "bg"}, "pill": {"border-radius": "4mm"}},
           "root": {"type": "col", "width": "fill", "height": "fill", "children": [
               {"type": "row", "width": "fill", "height": "hug", "columns": 2, "gap": "2mm", "children": [TILE, TILE]}]}}
TILES = {"tone": 2, "round": 0, "note": "Off"}
CHIP = {"type": "row", "width": "fill", "class": ["chip", pick(read("open", eq=1), "chip_open")], "children": [
    {"type": "label", "width": "fill", "text": "Front door"},
    {"type": "label", "text": pick(read("open", eq=1), "Open", "Shut")}]}
ROW = {"type": "row", "width": "fill", "children": [{"type": "label", "width": "fill", "text": read(".area")},
                                                     {"type": "label", "class": "cap", "text": read(".ago")}]}
# The security screen's column: the chips' grid and a list in one column, so a structural pick gated the list with it.
COLOURS = {"lumilang": 1, "id": "colour_repaint",
           "classes": {"chip": {"background-color": "surface-1", "border-radius": "1mm", "padding": "1mm"},
                       "chip_open": {"background-color": "warn", "color": "on-accent"}, "cap": {"font": "caption"}},
           "root": {"type": "row", "width": "fill", "height": "fill", "gap": "2mm", "children": [
               {"type": "label", "text": read("note")},
               {"type": "col", "width": "fill", "height": "fill", "gap": "2mm", "children": [
                   {"type": "row", "width": "fill", "columns": 2, "gap": "1mm", "children": [CHIP, dict(CHIP, children=[
                       {"type": "label", "text": "Back door"}])]},
                   {"type": "col", "width": "fill", "height": "fill", "each": {"$": "motion", "limit": 4}, "children": [ROW]}]}]}}
LISTS = {"lumilang": 1, "id": "list_patch", "classes": {"cap": {"font": "caption", "color": "muted"}},
         "root": {"type": "col", "width": "fill", "height": "fill", "gap": "2mm", "children": [
             {"type": "label", "text": read("note")},
             {"type": "col", "width": "fill", "height": "hug", "each": {"$": "motion", "limit": 4}, "children": [ROW]},
             {"type": "col", "width": "fill", "height": "fill", "each": {"$": "motion", "limit": 4}, "children": [ROW]}]}}
# A tag box's alarm pick moves its border width over its always-on class; a heading's pick names one font in both branches.
TAG = {"type": "row", "height": "hug", "gap": "1mm", "children": [
    {"type": "row", "width": "hug", "height": "hug", "class": ["tag", pick(read("level", gt=0), "tag_warn"),
                                                                pick(read("level", gt=1), "tag_alarm")],
     "children": [{"type": "label", "text": "P1"}]},
    {"type": "label", "text": "4.2", "class": ["ink", pick(read("dir", eq=1), "head_in", "head_out")]},
    {"type": "label", "text": read("note")}]}
SHAPED = {"lumilang": 1, "id": "shape_repaint",
          "classes": {"tag": {"background-color": "surface-2", "border-color": "muted", "border-width": 1, "border-radius": "1mm"},
                      "tag_warn": {"background-color": "warn", "border-color": "heat", "border-width": 2},
                      "tag_alarm": {"background-color": "heat", "border-width": 3, "border-radius": "2mm"},
                      "ink": {"color": "muted"}, "head_in": {"font": "title", "color": "heat"},
                      "head_out": {"font": "title", "color": "cool"}},
          "root": {"type": "col", "width": "fill", "height": "fill", "children": [
              {"type": "row", "width": "fill", "height": "hug", "columns": 2, "gap": "2mm", "children": [TAG, TAG]}]}}
TAGS = {"level": 0, "dir": 0, "note": "Off"}
MOTION = [{"area": "Hall", "ago": "2 min"}, {"area": "Garden", "ago": "14 min"}, {"area": "Garage", "ago": "1 h"}]
LIST_STEPS = [({"note": "a", "motion": MOTION}, {"note": "b", "motion": MOTION}, 8000)] + [
    ({"note": "a", "motion": MOTION}, {"note": "a", "motion": now}, None) for now in
    (MOTION + MOTION[:1], MOTION[:1], [], [dict(MOTION[0], ago="3 min")] + MOTION[1:], MOTION[::-1])] + [
    ({"note": "a", "motion": was}, {"note": "a", "motion": MOTION}, None) for was in (MOTION[:1], [])]
LIST_CHAINS = [[MOTION, [], MOTION[:2]], [MOTION, MOTION[:1], MOTION + MOTION[:1]], [MOTION[:1], MOTION, MOTION[:1]]]

TREND = {"lumilang": 1, "id": "trend_sample", "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {"type": "label", "text": read("note")},
    {"type": "line", "width": "fill", "height": "fill", "style": {"stroke-color": "accent", "stroke-width": 2},
     "poc-trend": {"value": {"$": "v"}, "min": 0, "max": 100}}]}}

RUNS = {"lumilang": 1, "id": "template_runs", "classes": {"dot": {"background-color": "accent"}, "tick": {"stroke-color": "fg", "stroke-width": 2},
                                                          "petal": {"fill-color": "accent"}, "hot": {"background-color": "warn"}, "num": {"font": "body", "color": "fg"}},
        "root": {"type": "box", "width": "fill", "height": "fill", "children": [
            {"type": "shapes", "width": "90%", "height": "40%", "at": [50, 30], "hidden": read("show", eq=0), "children": [
                {"type": "repeat", "count": 6, "children": [
                    {"type": "box", "class": "dot", "width": 12, "height": 12, "at": [calc("10 + 15 * i"), 30]}]},
                {"type": "repeat", "count": 8, "children": [
                    {"type": "line", "class": "tick", "points": [[50, 0], [50, 20]], "rotate": calc("i * 45")}]},
                {"type": "repeat", "count": 6, "children": [
                    {"type": "box", "class": "dot", "width": 8, "height": 8, "at": [calc("10 + 15 * i"), 70], "hidden": calc("lvl <= i")}]},
                {"type": "repeat", "count": 6, "children": [
                    {"type": "box", "class": "dot", "width": 6, "height": 6, "at": [calc("10 + 15 * i + shift"), 85]}]},
                {"type": "repeat", "count": 8, "children": [
                    {"type": "line", "class": "tick", "points": [[50, 0], [50, 12]], "rotate": calc("i * 45 + turn")}]},
                {"type": "repeat", "count": 6, "binding": {"v": {"$": "bars"}}, "children": [
                    {"type": "box", "class": "dot", "width": calc("3 + i"), "height": calc("v + lvl"), "at": [calc("8 + 14 * i"), 55]}]},
                {"type": "repeat", "count": 6, "children": [
                    {"type": "box", "class": ["dot", pick(calc("i < lvl"), "hot")], "width": 5, "height": 5, "at": [calc("8 + 14 * i"), 92]}]},
                {"type": "repeat", "count": 6, "children": [
                    {"type": "polygon", "class": "petal", "points": [[40, 0], [48, 0], [48, 14], [40, 14], [38, 7]],
                     "rotate": calc("i * 60 + turn"), "hidden": calc("lvl <= i")}]},
                {"type": "repeat", "count": 6, "binding": {"n": {"$": "names"}}, "children": [
                    {"type": "label", "class": "num", "text": read("n"), "at": [calc("10 + 15 * i + shift"), 98]}]},
                {"type": "repeat", "count": 6, "children": [
                    {"type": "label", "class": "num", "text": pick(calc("i < lvl"), "on", "off"),
                     "at": {"radius": 30, "angle": calc("i * 40 + turn")}, "hidden": calc("turn > i * 5 + 40")}]}]}]}}

CARD = {"type": "box", "width": "fill", "height": 90, "style": {"background-color": "surface-2"}}
BARS = {"lumilang": 1, "id": "bar_follows", "root": {"type": "col", "width": "fill", "height": "fill", "gap": 8, "scroll": "y",
                                                  "children": [CARD, CARD, CARD, CARD, dict(CARD, height=calc("v"))]}}

READS = {"show": 1, "lvl": 2, "shift": 0, "turn": 0, "bars": [4, 8, 12, 16, 20, 24], "names": ["a", "bb", "ccc", "d", "ee", "f"]}

# name, document, [(state before, state after, the area the step may invalidate or None)]
CASES = [
    ("lines", LINES, [({"v": 30}, {"v": 31}, 4 * 106 * 320 // 3), ({"v": 30}, {"v": 70}, None), ({"v": 70}, {"v": 12}, None)]),
    ("boxes", BOXES, [({"v": 60}, {"v": 61}, 14000), ({"v": 30}, {"v": 70}, None), ({"v": 70}, {"v": 12}, None)]),
    ("rails", RAILS, [({"v": v}, {"v": n}, None) for v, n in
                      ((1, 33), (33, 1), (2, 5), (5, 2), (3, 60), (60, 3), (1, 2), (40, 41))]),
    ("classes", CLASSES, [(TILES, dict(TILES, tone=1), 8000), (dict(TILES, tone=1), TILES, 8000),
                          (TILES, dict(TILES, tone=0), 8000), (TILES, dict(TILES, round=1), None)]),
    ("colours", COLOURS, [({"open": 0, "note": "x", "motion": MOTION}, {"open": 1, "note": "x", "motion": MOTION}, 32000),
                          ({"open": 1, "note": "x", "motion": MOTION}, {"open": 0, "note": "x", "motion": MOTION}, 32000)]),
    ("boxes2", SHAPED, [(TAGS, dict(TAGS, level=1), 8000), (dict(TAGS, level=1), dict(TAGS, level=2), 8000),
                        (dict(TAGS, level=2), TAGS, 8000), (TAGS, dict(TAGS, dir=1), 8000), (dict(TAGS, dir=1), TAGS, 8000)]),
    ("lists", LISTS, LIST_STEPS),
    ("trend", TREND, [({"v": 40, "note": "a"}, {"v": 40, "note": "b"}, 2000)]),
    ("runs", RUNS, [({"show": 0}, {"show": 1}, None), ({"show": 1}, {"show": 0}, None)]
     + [(dict(READS, **was), dict(READS, **now), None) for was, now in (
         ({}, {"lvl": 5}), ({"lvl": 5}, {"lvl": 1}), ({"lvl": 1}, {"lvl": 0}), ({}, {"shift": 9}), ({"shift": 9}, {"shift": -4}),
         ({}, {"turn": 20}), ({"turn": 20}, {"turn": 0}), ({}, {"lvl": 3, "shift": 5, "turn": 7}), ({"lvl": 3}, {"lvl": 3, "shift": 5}),
         ({"show": 0}, {"show": 1, "lvl": 4}), ({"show": 1, "lvl": 4}, {"show": 0, "lvl": 2}),
         ({}, {"bars": [6, 8, 12, 16, 20, 2]}), ({"bars": [6, 8, 12, 16, 20, 2]}, {"bars": [6, 8, 12, 16, 20, 2], "lvl": 5}),
         ({"bars": [30, 8, 12, 16, 20, 24]}, {"bars": [4, 8, 12, 16, 20, 24]}),
         ({}, {"names": ["a", "bb", "cc", "d", "e", "f"]}), ({"names": ["x", "bb", "ccc", "d", "ee", "ff"]}, {"names": ["a", "bb", "ccc", "d", "ee", "f"]}),
         ({}, {"names": ["a", "bb", "ccc", "d", "ee", "f"], "shift": 6}), ({"shift": 6}, {"shift": 6, "names": ["", "", "", "", "", ""]}),
         ({}, {"lvl": 4, "turn": 12}), ({"lvl": 4}, {"lvl": 4, "turn": 80}), ({"turn": 80}, {"turn": 0, "lvl": 0}),
         ({"names": ["11", "22", "33", "44", "55", "66"]}, {"names": ["22", "11", "44", "33", "66", "55"]}))]),
    ("bars", BARS, [({"v": 120}, {"v": 30}, None), ({"v": 30}, {"v": 120}, None)]),
]


def chain_step(binary, doc, motions):
    """Patches through `motions` on one tree: its phases, the area the last invalidated, and whether its last
    framebuffer hash (`--inval`) is the last state's built fresh."""
    def run(args):
        result = render_at(binary, doc, W, H, ["--partial", *args, "--phases", "2", "--inval"], "hearth-dark")
        return (json.loads(re.search(r"^@@PHASES (\{.*\})$", result.stdout, re.M).group(1)),
                [json.loads(line) for line in re.findall(r"^@@INV (\{.*\})$", result.stderr, re.M)])
    states = [json.dumps({"note": "a", "motion": motion}) for motion in motions]
    phases, invalidated = run(["--state", states[0], "--again-state", states[1],
                               *sum((["--then-state", state] for state in states[2:]), [])])
    return phases, invalidated[-1]["area_px"], invalidated[-1]["fb"] == run(["--state", states[-1]])[1][0]["fb"]


def chosen(names):
    """The cases `names` picks, every case when it is empty."""
    if {"-h", "--help"} & set(names):
        sys.exit(__doc__)
    unknown = set(names) - {name for name, _, _ in CASES}
    if unknown:
        sys.exit(f"test_narrow_repaint: no case {', '.join(sorted(unknown))}")
    return [entry for entry in CASES if not names or entry[0] in names]


def main(names):
    cases = chosen(names)
    binary = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails = steps = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name, body, case in cases:
            doc = Path(tmp) / f"{name}.lumi.json"
            doc.write_text(json.dumps(body))
            for number, (was, now, bound) in enumerate(case):
                phases, area, same = patch_step(binary, doc, W, H, was, now, tmp, f"{name}{number}")
                moved = {key: (was.get(key), value) for key, value in now.items() if was.get(key) != value}
                narrow = bound is None or area < bound
                fails += step_verdict(f"{name} {moved}", phases, area, same, narrow and not phases.get("patch_rebuilt"))
                steps += 1
        doc = Path(tmp) / "lists.lumi.json"
        for motions in LIST_CHAINS if any(name == "lists" for name, _, _ in cases) else []:
            phases, area, same = chain_step(binary, doc, motions)
            fails += step_verdict(f"lists rows {' -> '.join(str(len(motion)) for motion in motions)}", phases, area, same,
                                  area < W * H)
            steps += 1
    return verdicts(steps, fails)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
