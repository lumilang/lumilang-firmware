"""@req UI-104 - a 3D scene through the real renderer: what the parser packs, and a point that moves with state.

    python3 plugin/host/render/test_scene3d_render.py

PACKED   an extrusion whose profile is small positive pairs (which the parser packs as a `points` list) draws the
         same pixels as the same solid written with a profile it does not pack.
MOVING   a box bound to a key that rises past a cuboid: patched from one state to the next, the glass equals that
         state built fresh, so its bounds and its place in the order follow the key.
"""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, patch_step, read_rgb, render_at  # noqa: E402

W, H = 480, 320
CAMERA = {"angle": {"$": "yaw"}, "pitch": 30, "scale": [6, 8], "at": [50, 70], "light": [-0.3, 0.55, 0.78], "levels": [0.4]}


def scene(children):
    return {"lumilang": 1, "id": "scene3d_render", "classes": {"wall0": {"fill_color": "#c02020"}, "wall1": {"fill_color": "#c02020"},
                                                             "dot": {"background_color": "#20c020"}},
            "root": {"type": "box", "width": "fill", "height": "fill", "style": {"background_color": "#000000", "padding": 0},
                     "children": [{"type": "shapes", "width": "100%", "height": "100%", "camera": CAMERA, "children": children}]}}


def red_pixels(exe, tmp, name, doc, state):
    path = Path(tmp) / f"{name}.json"
    path.write_text(json.dumps(doc))
    render_at(exe, path, W, H, ["--state", json.dumps(state), "--raw", f"{tmp}/{name}"])
    px = read_rgb(Path(f"{tmp}/{name}-{W}x{H}.rgb"), W, H)
    return sum(1 for o in range(0, len(px), 3) if px[o] > 150 and px[o + 1] < 60 and px[o + 2] < 60)   # #c02020 in RGB565


def main():
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        profile = [[0, 0], [2, 0], [2, 1.5], [1, 2.5], [0, 1.5]]
        packed = scene([{"type": "extrusion", "class": "wall", "position": [0, -1, 0], "size": [4], "points": profile}])
        plain = scene([{"type": "extrusion", "class": "wall", "position": [0, 9, 0], "size": [4],
                        "points": [[y - 10, z] for y, z in profile]}])
        a, b = (red_pixels(exe, tmp, n, d, {"yaw": 30}) for n, d in (("packed", packed), ("plain", plain)))
        print(f"{'ok  ' if a == b and a > 500 else 'FAIL'} PACKED: {a} red pixels packed, {b} unpacked")
        if not (a == b and a > 500):
            fails.append("PACKED")
        moving = scene([{"type": "cuboid", "class": "wall", "position": [0, 0, 0], "size": [3, 3, 3]},
                        {"type": "box", "class": "dot", "position": [0, 2.5, {"$": "h"}], "width": 30, "height": 30}])
        path = Path(tmp) / "moving.json"
        path.write_text(json.dumps(moving))
        for was, now in ((0.5, 2.5), (2.5, 5.0), (5.0, 0.5)):
            _, _, same = patch_step(exe, path, W, H, {"yaw": 200, "h": was}, {"yaw": 200, "h": now}, tmp, f"m{was}")
            print(f"{'ok  ' if same else 'FAIL'} MOVING: h {was} -> {now} patched equals built")
            if not same:
                fails.append(f"MOVING {was}->{now}")
    if fails:
        sys.exit(f"test_scene3d_render: {len(fails)} failed: {', '.join(fails)}")
    print("test_scene3d_render: ok")


if __name__ == "__main__":
    main()
