"""@req UI-92 - a line whose points move repaints where its moved edges were and are, and nothing it left is stale.

    python3 plugin/host/render/test_line_moved_edges.py

line_repaint() invalidates the box the moved edges sweep (a fill's flat sweeps none), not the line's whole bounds.
Each case patches a state, then the renderer's own full redraw (`--inval`) must find no pixel the partial frames
missed, the patched glass must equal the new state drawn fresh, and the level step must stay a strip.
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
LEVEL = {"expr": "100 - v"}
DOC = {"lumilang": 1, "id": "moved_edges",
       "classes": {"rim": {"stroke_color": "fg", "stroke_width": 3}, "pane": {"border_radius": "4mm", "clip": True,
                                                                           "background_color": "surface_2"}},
       "root": {"type": "row", "width": "fill", "height": "fill", "gap": "2mm", "children": [
           {"type": "box", "class": "pane", "width": "18mm", "height": "fill", "children": [
               {"type": "polygon", "width": "100%", "height": "100%", "at": [50, 50], "style": {"fill_color": "accent"},
                "points": [[0, 100], [0, LEVEL], [100, LEVEL], [100, 100]]}]},
           {"type": "box", "width": "18mm", "height": "fill", "children": [
               {"type": "polygon", "width": "100%", "height": "100%", "at": [50, 50], "style": {"fill_color": "heat"},
                "points": [[0, 100], [0, 40], [30, 45], [50, {"expr": "v"}], [70, 45], [100, 40], [100, 100]]}]},
           {"type": "box", "width": "18mm", "height": "fill", "children": [
               {"type": "line", "width": "100%", "height": "100%", "at": [50, 50], "class": "rim",
                "points": [[10, 10], [50, {"expr": "v"}], [90, 20], [60, 90]]}]},
           {"type": "box", "width": "18mm", "height": "fill", "children": [
               {"type": "polygon", "width": "100%", "height": "100%", "at": [50, 50], "class": "rim",
                "style": {"fill_color": "cool"}, "points": [[10, 90], [{"expr": "v"}, 10], [90, 90]]}]}]}}
STEPS = [(30, 31), (30, 70), (70, 12)]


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
        doc = Path(tmp) / "moved_edges.lumi.json"
        doc.write_text(json.dumps(DOC))
        for a, b in STEPS:
            sa, sb = json.dumps({"v": a}), json.dumps({"v": b})
            r = run(exe, doc, ["--partial", "--state", sa, "--again-state", sb, "--phases", "2", "--inval"])
            ph = json.loads(re.search(r"^@@PHASES (\{.*\})$", r.stdout, re.M).group(1))
            inv = [json.loads(m) for m in re.findall(r"^@@INV (\{.*\})$", r.stderr, re.M) if '"phase":2' in m]
            area = sum(x["area_px"] for x in inv)
            patched = run(exe, doc, ["--partial", "--state", sa, "--again-state", sb, "--ticks", "60",
                                     "--raw", f"{tmp}/p{a}"])
            fresh = run(exe, doc, ["--partial", "--state", sb, "--ticks", "60", "--raw", f"{tmp}/f{a}"])
            same = read_rgb(Path(f"{tmp}/p{a}-{W}x{H}.rgb"), W, H) == read_rgb(Path(f"{tmp}/f{a}-{W}x{H}.rgb"), W, H)
            del patched, fresh
            # One step moves an edge of each of four shapes: what they sweep, not one box round all four (126 k px).
            narrow = (a, b) != (30, 31) or area < 4 * 106 * 320 // 3
            ok = ph.get("stale_px") == 0 and same and narrow
            print(f"{'ok  ' if ok else 'FAIL'} v {a} -> {b}: {area} px invalidated, stale {ph.get('stale_px')}, "
                  f"patched {'=' if same else '!='} fresh")
            fails += not ok
    print(f"{len(STEPS)} step(s), {fails} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
