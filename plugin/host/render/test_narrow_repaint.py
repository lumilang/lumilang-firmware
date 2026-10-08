"""@req UI-92 - a change repaints what it changes: moved edges, moved boxes, a swapped paint; nothing it left is stale.

    python3 plugin/host/render/test_narrow_repaint.py

Three documents, each patched step by step (render_test_util.patch_step()): the renderer's own full redraw
(`--inval`) must find no pixel the partial frames missed, the patched glass must equal the new state built fresh,
and the first step of each must stay within its bound, which the whole-area repaint before UI-92 broke.

  lines    line_repaint() invalidates what the moved edges sweep (a fill's flat sweep is nothing), never the line's
           whole bounds, and lines far apart stay apart: a level fill in a clipped pane, a meniscus, a stroke and an
           outlined triangle each move a point (126 k px before, about 40 k after).
  boxes    a plain box changes only from each moved edge to where it went (patches/lvgl/0004, and a `shapes` box the
           same): bars that grow, boxes that slide, rounded, bordered, outlined and graded (28,710 px before, 7,107).
  rails    a slider fill from 1 % to 60 % wide, as a box and a `shapes` box: a width that changes the clamp on its
           corner radius repaints the corners of the edge that held too.
  classes  a pick that only swaps paint a class the node always has also states is repainted in place (LUMIP_REPAINT):
           a chip in a hugging tile under a grid, whose pick rebuilt the grid (23,040 px before, 4,608); a pick that
           changes a corner, not paint, still rebuilds, and still draws.
"""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, patch_step, step_verdict, verdicts  # noqa: E402

W, H = 480, 320
LEVEL, GROW, AT = {"expr": "100 - v"}, {"expr": "v * 1%"}, {"expr": "v"}
FILL = {"type": "polygon", "width": "100%", "height": "100%", "at": [50, 50]}
LINES = {"lumilang": 1, "id": "moved_edges",
         "classes": {"rim": {"stroke_color": "fg", "stroke_width": 3},
                     "pane": {"border_radius": "4mm", "clip": True, "background_color": "surface_2"}},
         "root": {"type": "row", "width": "fill", "height": "fill", "gap": "2mm", "children": [
             {"type": "box", "class": "pane", "width": "18mm", "height": "fill", "children": [
                 dict(FILL, style={"fill_color": "accent"}, points=[[0, 100], [0, LEVEL], [100, LEVEL], [100, 100]])]},
             {"type": "box", "width": "18mm", "height": "fill", "children": [
                 dict(FILL, style={"fill_color": "heat"},
                      points=[[0, 100], [0, 40], [30, 45], [50, AT], [70, 45], [100, 40], [100, 100]])]},
             {"type": "box", "width": "18mm", "height": "fill", "children": [
                 dict(FILL, type="line", **{"class": "rim"}, points=[[10, 10], [50, AT], [90, 20], [60, 90]])]},
             {"type": "box", "width": "18mm", "height": "fill", "children": [
                 dict(FILL, **{"class": "rim"}, style={"fill_color": "cool"}, points=[[10, 90], [AT, 10], [90, 90]])]}]}}
BOXES = {"lumilang": 1, "id": "box_moved_edges",
         "classes": {"bar": {"background_color": "accent", "border_radius": "2mm", "border_width": 2, "border_color": "fg"},
                     "rim": {"background_color": "heat", "outline_width": 3, "outline_color": "cool"},
                     "fade": {"background_color": "surface_2", "gradient_to": "light"}},
         "root": {"type": "row", "width": "fill", "height": "fill", "gap": "2mm", "children": [
             {"type": "box", "width": "16mm", "height": "fill", "children": [
                 {"type": "box", "class": "bar", "width": "100%", "height": GROW, "at": [50, 100]}]},
             {"type": "box", "width": "16mm", "height": "fill", "children": [
                 {"type": "box", "class": "rim", "width": "60%", "height": "10mm", "at": [50, AT]}]},
             {"type": "shapes", "width": "30mm", "height": "fill", "children": [
                 {"type": "box", "class": "fade", "width": "80%", "height": GROW, "at": [50, 0],
                  "style": {"border_radius": "3mm"}},
                 {"type": "box", "class": "bar", "width": "40%", "height": "8%", "at": [50, AT]}]}]}}
# A slider's fill narrower than its corners: their radius is clamped to half its width, so a resize reshapes the
# corners on the edge that held too (HA's rail; a fill grown from 1 % kept square left corners on glass).
RAIL = {"type": "box", "width": "60mm", "height": "9mm", "style": {"background_color": "surface_2", "border_radius": "2mm"},
        "children": [{"type": "box", "class": "bar", "height": "fill", "width": GROW, "style": {"border_width": 0}}]}
RAILS = {"lumilang": 1, "id": "rail_corners", "classes": BOXES["classes"],
         "root": {"type": "col", "width": "fill", "height": "fill", "gap": "2mm", "children": [
             RAIL, {"type": "shapes", "width": "60mm", "height": "9mm", "children": [
                 {"type": "box", "class": "bar", "height": "100%", "width": GROW, "at": [0, 50],
                  "style": {"border_width": 0}}]}]}}
TONE = {"$": "tone", "gt": 0, "then": [{"$": "tone", "eq": 1, "then": "warm"}, {"$": "tone", "eq": 2, "then": "cold"}]}
TILE = {"type": "row", "height": "hug", "gap": "1mm", "children": [
    {"type": "col", "class": ["chip", TONE], "children": [
        {"type": "label", "text": "A", "class": ["glyph", {"$": "tone", "gt": 0, "then": "lit"}]}]},
    {"type": "box", "class": ["chip", {"$": "round", "eq": 1, "then": "pill"}]},
    {"type": "label", "text": {"$": "note"}}]}
CLASSES = {"lumilang": 1, "id": "class_repaint",
           "classes": {"chip": {"background_color": "surface_2", "border_radius": "2mm", "width": "8mm", "height": "8mm"},
                       "warm": {"background_color": "heat"}, "cold": {"background_color": "cool"},
                       "glyph": {"color": "muted"}, "lit": {"color": "bg"}, "pill": {"border_radius": "4mm"}},
           "root": {"type": "col", "width": "fill", "height": "fill", "children": [
               {"type": "row", "width": "fill", "height": "hug", "columns": 2, "gap": "2mm", "children": [TILE, TILE]}]}}
TILES = {"tone": 2, "round": 0, "note": "Off"}

# name, document, [(state before, state after, the area the step may invalidate or None)]
CASES = [
    ("lines", LINES, [({"v": 30}, {"v": 31}, 4 * 106 * 320 // 3), ({"v": 30}, {"v": 70}, None), ({"v": 70}, {"v": 12}, None)]),
    ("boxes", BOXES, [({"v": 60}, {"v": 61}, 14000), ({"v": 30}, {"v": 70}, None), ({"v": 70}, {"v": 12}, None)]),
    ("rails", RAILS, [({"v": v}, {"v": n}, None) for v, n in
                      ((1, 33), (33, 1), (2, 5), (5, 2), (3, 60), (60, 3), (1, 2), (40, 41))]),
    ("classes", CLASSES, [(TILES, dict(TILES, tone=1), 8000), (dict(TILES, tone=1), TILES, 8000),
                          (TILES, dict(TILES, tone=0), 8000), (TILES, dict(TILES, round=1), None)]),
]


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails = steps = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name, body, case in CASES:
            doc = Path(tmp) / f"{name}.lumi.json"
            doc.write_text(json.dumps(body))
            for n, (was, now, bound) in enumerate(case):
                ph, area, same = patch_step(exe, doc, W, H, was, now, tmp, f"{name}{n}")
                moved = {k: (was.get(k), v) for k, v in now.items() if was.get(k) != v}
                narrow = bound is None or area < bound
                fails += step_verdict(f"{name} {moved}", ph, area, same, narrow and not ph.get("patch_rebuilt"))
                steps += 1
    return verdicts(steps, fails)


if __name__ == "__main__":
    sys.exit(main())
