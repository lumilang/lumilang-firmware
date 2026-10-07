"""@req UI-93 - a shape a finger moves draws coarse edges while it moves, and at rest its group repaints it whole.

    python3 plugin/host/render/test_motion_rest.py

A pad whose drag writes `v`, over a group of four triangles that `v` moves: two opaque ones in two colours and two
translucent ones, each pair sharing an edge. Mid-drag the group draws coarse edges: no colour but the background,
the fills and the translucent fill over the background. After the finger lifts, the frame is the one a fresh render
at the dragged value draws: no coarse pixel survives the rest.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, read_rgb  # noqa: E402

W, H = 480, 320
A, B = [[3, 10], [27, 22], [10, 90]], [[27, 22], [23, 86], [10, 90]]   # points in % of the group's box


def tri(pts, cls, dx):
    return {"type": "polygon", "class": cls, "width": "100%", "height": "100%",
            "points": [[{"expr": f"{x + dx} + v / 5"}, y] for x, y in pts]}


DOC = {"lumilang": 1, "id": "mr", "classes": {"a": {"fill_color": "danger"}, "b": {"fill_color": "ok"},
                                           "h": {"fill_color": "accent", "opacity": 50}},
       "root": {"type": "col", "children": [
           {"type": "box", "id": "pad", "width": 300, "height": 40,
            "drag": {"x": {"set": "v", "min": 0, "max": 100, "step": 1}, "start": "press"}},
           {"type": "shapes", "id": "g", "width": 300, "height": 100, "binding": {"v": {"$": "v"}},
            "children": [tri(A, "a", 0), tri(B, "b", 0), tri(A, "h", 40), tri(B, "h", 40)]}]}}
ARGS = ["--size", f"{W}x{H}", "--dpi", "150", "--partial"]


def render(exe, doc, *args):
    r = subprocess.run([str(exe), *ARGS, "--doc", str(doc), *args], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test_motion_rest: a render exited {r.returncode}: {r.stderr[-300:]}")
    return r.stdout


def colours(frame, box):
    x0, y0, x1, y1 = box
    return {frame[(y * W + x) * 3:(y * W + x) * 3 + 3] for y in range(y0, y1) for x in range(x0, x1)}


def checks(mid, end, still, box):
    """What a mid-drag frame, the frame after the rest and a fresh render at the end value must show."""
    fails = []
    if len(colours(mid, box)) > 4:
        fails.append(f"mid-drag the group drew {len(colours(mid, box))} colours: its edges were not coarse")
    if len(colours(still, box)) <= 4:
        fails.append("drawn at rest the group drew no antialiased edge")
    differ = sum(1 for i in range(0, W * H * 3, 3) if end[i:i + 3] != still[i:i + 3])
    if differ:
        fails.append(f"after the drag's rest {differ} px differ from a fresh render at v 100: coarse pixels survived")
    return fails


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        doc = tmp / "mr.lumi.json"
        doc.write_text(json.dumps(DOC))
        tree = render(exe, doc, "--state", '{"v": 0}')
        rows = {r["name"]: r for r in (json.loads(m) for m in re.findall(r"^@@W (\{.*\})$", tree, re.M))}
        if "pad" not in rows or "g" not in rows:
            sys.exit("test_motion_rest: no pad or group in the tree")
        p, g = rows["pad"], rows["g"]
        y = p["y"] + p["h"] // 2
        render(exe, doc, "--no-tree", "--state", '{"v": 0}', "--board-loop", "--raw", str(tmp / "drag"),
               "--drag-xy", f"{p['x'] + 5},{y},{p['x'] + p['w'] + 40},{y},12,400,0")
        render(exe, doc, "--no-tree", "--state", '{"v": 100}', "--raw", str(tmp / "fresh"))
        mid = (tmp / "drag-drag.rgb").read_bytes()[6 * W * H * 3:7 * W * H * 3]
        fails = checks(mid, read_rgb(tmp / f"drag-{W}x{H}.rgb", W, H), read_rgb(tmp / f"fresh-{W}x{H}.rgb", W, H),
                       (g["x"], g["y"], g["x"] + g["w"], g["y"] + g["h"]))
    for f in fails:
        print(f"FAIL {f}")
    if not fails:
        print("ok   the drag drew coarse edges and its rest the fresh frame")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
