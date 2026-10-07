"""@req UI-92 - a box that moves or resizes repaints along the edges that moved, and nothing it left is stale.

    python3 plugin/host/render/test_box_moved_edges.py

A plain box (one colour, or a gradient across the axis that did not move; corners, border and outline) changes only
from each moved edge to where it went: LVGL's resize and move ask LumiLang (patches/lvgl/0004), and a `shapes` box does
the same. Each step patches a state; the renderer's own full redraw (`--inval`) must find no pixel the partial frames
missed, the patched glass must equal the new state drawn fresh, and a one-step grow must stay a few strips.
"""
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, read_rgb  # noqa: E402

W, H = 480, 320
GROW = {"expr": "v * 1%"}
DOC = {"lumilang": 1, "id": "box_moved_edges",
       "classes": {"bar": {"background_color": "accent", "border_radius": "2mm", "border_width": 2,
                           "border_color": "fg"},
                   "rim": {"background_color": "heat", "outline_width": 3, "outline_color": "cool"},
                   "fade": {"background_color": "surface_2", "gradient_to": "light"}},
       "root": {"type": "row", "width": "fill", "height": "fill", "gap": "2mm", "children": [
           {"type": "box", "width": "16mm", "height": "fill", "children": [
               {"type": "box", "class": "bar", "width": "100%", "height": GROW, "at": [50, 100]}]},
           {"type": "box", "width": "16mm", "height": "fill", "children": [
               {"type": "box", "class": "rim", "width": "60%", "height": "10mm", "at": [50, {"expr": "v"}]}]},
           {"type": "shapes", "width": "30mm", "height": "fill", "children": [
               {"type": "box", "class": "fade", "width": "80%", "height": GROW, "at": [50, 0],
                "style": {"border_radius": "3mm"}},
               {"type": "box", "class": "bar", "width": "40%", "height": "8%", "at": [50, {"expr": "v"}]}]}]}}
STEPS = [(60, 61), (30, 70), (70, 12)]


def run(exe, doc, args):
    r = subprocess.run([str(exe), "--size", f"{W}x{H}", "--dpi", "150", "--doc", str(doc), "--no-tree"] + args,
                       capture_output=True, text=True, env={**os.environ, "LUMILANG_THEME": "hearth-dark"})
    if r.returncode:
        sys.exit(f"render: exit {r.returncode}\n{r.stdout[-800:]}\n{r.stderr[-800:]}")
    return r


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "box_moved_edges.lumi.json"
        doc.write_text(json.dumps(DOC))
        for a, b in STEPS:
            sa, sb = json.dumps({"v": a}), json.dumps({"v": b})
            r = run(exe, doc, ["--partial", "--state", sa, "--again-state", sb, "--phases", "2", "--inval"])
            ph = json.loads(re.search(r"^@@PHASES (\{.*\})$", r.stdout, re.M).group(1))
            area = sum(json.loads(m)["area_px"] for m in re.findall(r"^@@INV (\{.*\})$", r.stderr, re.M)
                       if '"phase":2' in m)
            run(exe, doc, ["--partial", "--state", sa, "--again-state", sb, "--ticks", "60", "--raw", f"{tmp}/p{a}"])
            run(exe, doc, ["--partial", "--state", sb, "--ticks", "60", "--raw", f"{tmp}/f{a}"])
            same = read_rgb(Path(f"{tmp}/p{a}-{W}x{H}.rgb"), W, H) == read_rgb(Path(f"{tmp}/f{a}-{W}x{H}.rgb"), W, H)
            # A one-point step moves an edge or two of four boxes: strips, not their boxes (28,710 px without, 7,107 with).
            narrow = (a, b) != (60, 61) or area < 14000
            ok = ph.get("stale_px") == 0 and same and narrow
            print(f"{'ok  ' if ok else 'FAIL'} v {a} -> {b}: {area} px invalidated, stale {ph.get('stale_px')}, "
                  f"patched {'=' if same else '!='} fresh")
            fails += not ok
    print(f"{len(STEPS)} step(s), {fails} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
