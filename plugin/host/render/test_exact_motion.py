#!/usr/bin/env python3
# @req UI-205
"""Moving edges drawn exact: with --exact-motion a shape in motion draws the pixels it draws held still; without, a panel's coarse cut.

    python3 plugin/host/render/test_exact_motion.py     (builds tier 2 as the phone does: 32-bit, LUMILANG_EXACT_MOTION)

A pad whose drag moves a group: once of shallow open lines, once of a triangle. With the switch on, the drag's frame (the finger
still down) is the frame a fresh render at some value the drag reached draws; without it, it is no such frame, so the check can
fail. A finger turning turntable_house_3d fills no face below full quality and needs no settle repaint with the switch on, and
does both without it.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from render_test_util import ROOT, read_rgb  # noqa: E402
sys.path.insert(0, str(ROOT / "tools"))
from lumilangvalues import calc  # noqa: E402

WIDTH, HEIGHT = 480, 320
FIRST, LAST = 70, 100   # the values the drag may reach
HOUSE = ROOT / "lumilang" / "examples" / "turntable_house_3d" / "turntable_house_3d.lumi.json"


def document(kind):
    if kind == "lines":
        shapes = [{"type": "line", "class": "ink", "width": "100%", "height": "100%", "at": [calc("10 + v / 5"), 10],
                   "points": [[5, 6 + 14 * index], [60, 11 + 14 * index]]} for index in range(4)]
    else:
        shapes = [{"type": "polygon", "class": "fill", "width": "100%", "height": "100%",
                   "points": [[calc(f"{x} + v / 5"), y] for x, y in [[10, 10], [70, 30], [15, 90]]]}]
    return {"lumilang": 1, "id": "exact", "classes": {"ink": {"stroke-color": "fg", "stroke-width": 2}, "fill": {"fill-color": "accent"}},
            "root": {"type": "col", "children": [
                {"type": "box", "id": "pad", "width": 300, "height": 40, "drag": {"x": {"set": "v", "min": 0, "max": 100, "step": 1}, "start": "press"}},
                {"type": "shapes", "id": "g", "width": 300, "height": 100, "binding": {"v": {"$": "v"}}, "children": shapes}]}}


def build():
    run = subprocess.run([sys.executable, str(ROOT / "plugin" / "host" / "harness.py"), "render", "clock-faces", "--android-colour", "--no-tree"],
                         cwd=ROOT, capture_output=True, text=True)
    if run.returncode:
        sys.exit(f"test_exact_motion: the 32-bit render build failed: {run.stderr[-300:]}")
    renderer = ROOT / "plugin" / "host" / "build" / "t2" / "t2-clock-faces-colour32" / "render"
    if not renderer.exists():
        sys.exit(f"test_exact_motion: no {renderer}")
    return renderer


def render(renderer, doc, *args):
    run = subprocess.run([str(renderer), "--size", f"{WIDTH}x{HEIGHT}", "--dpi", "150", "--partial", "--doc", str(doc), *args], capture_output=True, text=True)
    if run.returncode:
        sys.exit(f"test_exact_motion: a render exited {run.returncode}: {run.stderr[-300:]}")
    return run.stdout


def region(frame, left, top, right, bottom):
    return b"".join(frame[(row * WIDTH + left) * 3:(row * WIDTH + right) * 3] for row in range(top, bottom))


class Group:
    def __init__(self, renderer, scratch, kind):
        self.renderer, self.scratch = renderer, scratch
        self.path = scratch / f"{kind}.lumi.json"
        self.path.write_text(json.dumps(document(kind)))
        rows = {}
        for text in render(renderer, self.path, "--state", '{"v": 0}').splitlines():
            if text.startswith("@@W "):
                row = json.loads(text[4:])
                rows[row["name"]] = row
        if "pad" not in rows or "g" not in rows:
            sys.exit("test_exact_motion: no pad or group in the tree")
        self.pad, group = rows["pad"], rows["g"]
        self.box = (group["x"], group["y"], group["x"] + group["w"], group["y"] + group["h"])

    def drag(self, *switch):
        """The group's pixels with the finger still down after a drag."""
        y = self.pad["y"] + self.pad["h"] // 2
        render(self.renderer, self.path, "--no-tree", "--state", '{"v": 0}', "--board-loop", *switch, "--raw", str(self.scratch / "d"),
               "--drag-xy", f"{self.pad['x'] + 5},{y},{self.pad['x'] + self.pad['w'] - 5},{y},12,400,0")
        return region((self.scratch / "d-drag.rgb").read_bytes()[12 * WIDTH * HEIGHT * 3:13 * WIDTH * HEIGHT * 3], *self.box)

    def still(self, value):
        render(self.renderer, self.path, "--no-tree", "--state", json.dumps({"v": value}), "--raw", str(self.scratch / "r"))
        return region(read_rgb(self.scratch / f"r-{WIDTH}x{HEIGHT}.rgb", WIDTH, HEIGHT), *self.box)


def scene_stats(renderer, *switch):
    """turntable_house_3d turned by a finger: faces filled below full quality and settle repaints (`@@S3`)."""
    out = render(renderer, HOUSE, "--no-tree", "--scene-counts", "--board-loop", *switch, "--drag-xy", f"{WIDTH // 2},{HEIGHT // 2},{WIDTH * 3 // 4},{HEIGHT // 2},8,400")
    found = re.search(r"^@@S3 (\{.*\})$", out, re.M)
    if not found:
        sys.exit(f"--scene-counts printed no @@S3:\n{out[-400:]}")
    return json.loads(found.group(1))


def checks(renderer, scratch):
    fails = []
    for kind in ("lines", "polygon"):
        group = Group(renderer, scratch, kind)
        still = {group.still(value) for value in range(FIRST, LAST + 1)}
        if group.drag("--exact-motion") not in still:
            fails.append(f"{kind}: with --exact-motion the moving frame is no still frame at v {FIRST}..{LAST}")
        if group.drag() in still:
            fails.append(f"{kind}: without the switch the moving frame is a still frame, so this check cannot fail")
    exact, panel = scene_stats(renderer, "--exact-motion"), scene_stats(renderer)
    if exact != {"settles": 0, "moving_fills": 0}:
        fails.append(f"scene: with --exact-motion a turn filled faces coarse or settled ({exact})")
    if not panel["moving_fills"]:
        fails.append(f"scene: without the switch no face was filled coarse ({panel}), so this check cannot fail")
    return fails, panel


def main():
    renderer = build()
    with tempfile.TemporaryDirectory() as directory:
        fails, panel = checks(renderer, Path(directory))
    for failure in fails:
        print(f"FAIL {failure}")
    if not fails:
        print(f"ok   moving lines, a polygon and a turning scene draw as held still with --exact-motion; without it the panel's cut shows ({panel})")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
