"""@req UI-93 - a shape a finger moves draws cheaper edges while it moves, and at rest its group repaints it whole.

    python3 plugin/host/render/test_motion_rest.py

A pad whose drag writes `v`, over a group of four triangles that `v` moves: two opaque ones in two colours and two
translucent ones, each pair sharing an edge. The drag's last frame, the finger still down, is not the frame a fresh render at
the value it reached draws; after the finger lifts and the group rests, it is: no motion pixel survives the rest.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, read_rgb  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc  # noqa: E402

W, H = 480, 320
A, B = [[3, 10], [27, 22], [10, 90]], [[27, 22], [23, 86], [10, 90]]   # points in % of the group's box


def tri(pts, cls, dx):
    return {"type": "polygon", "class": cls, "width": "100%", "height": "100%",
            "points": [[calc(f"{x + dx} + v / 5"), y] for x, y in pts]}


DOC = {"lumilang": 1, "id": "mr", "classes": {"a": {"fill-color": "danger"}, "b": {"fill-color": "ok"},
                                           "h": {"fill-color": "accent", "opacity": 50}},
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


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        doc = tmp / "mr.lumi.json"
        doc.write_text(json.dumps(DOC))
        tree = render(exe, doc, "--state", '{"v": 0}')
        rows = {r["name"]: r for r in (json.loads(m) for m in re.findall(r"^@@W (\{.*\})$", tree, re.M))}
        if "pad" not in rows:
            sys.exit("test_motion_rest: no pad in the tree")
        p = rows["pad"]
        y = p["y"] + p["h"] // 2
        render(exe, doc, "--no-tree", "--state", '{"v": 0}', "--board-loop", "--raw", str(tmp / "drag"),
               "--drag-xy", f"{p['x'] + 5},{y},{p['x'] + p['w'] - 5},{y},12,400,0")
        last = (tmp / "drag-drag.rgb").read_bytes()[12 * W * H * 3:13 * W * H * 3]   # moved, the finger still down
        end = read_rgb(tmp / f"drag-{W}x{H}.rgb", W, H)
        fresh = {}   # each value the drag may have reached, drawn fresh
        for v in range(70, 101):
            render(exe, doc, "--no-tree", "--state", json.dumps({"v": v}), "--raw", str(tmp / "fresh"))
            fresh[read_rgb(tmp / f"fresh-{W}x{H}.rgb", W, H)] = v
        if end not in fresh:
            fails.append("after the drag's rest no fresh render at v 70..100 draws the same frame: motion pixels survived")
        if last in fresh:
            fails.append(f"the drag's last moving frame is the fresh render at v {fresh[last]}: no cheaper edges in motion")
    for f in fails:
        print(f"FAIL {f}")
    if not fails:
        print(f"ok   the drag drew cheaper edges and its rest the fresh frame at v {fresh[end]}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
