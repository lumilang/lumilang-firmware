#!/usr/bin/env python3
# @req UI-205
"""The line feather: one amount 0..100 for every open line a finger moves; 0 draws as before.

    python3 plugin/host/render/test_line_feather.py     (builds tier 2 as the phone does: 32-bit, LUMILANG_LINE_FEATHER)

A pad whose drag moves a group of shallow lines and a triangle. With an amount above 0 the lines' moving frame is the frame a fresh render
at the value it reached draws (exact coverage); at 0 it is the cheap two-pixel step. The triangle is no line: the amount leaves it alone.
The amount narrows the coverage ramp (fewer soft pixels as it falls), above 100 reads as 100, and at rest 0 and 100 draw the same pixels.
"""
import json
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from render_test_util import ROOT, read_rgb  # noqa: E402
sys.path.insert(0, str(ROOT / "tools"))
from lumilangvalues import calc  # noqa: E402

WIDTH, HEIGHT = 480, 320
FIRST, LAST = 70, 100   # the values the drag may reach
TRIANGLE = [[40, 80], [70, 98], [45, 98]]


def document():
    lines = [{"type": "line", "class": "ink", "width": "100%", "height": "100%", "at": [calc("10 + v / 5"), 50],
              "points": [[5, 6 + 14 * index], [60, 11 + 14 * index]]} for index in range(4)]
    triangle = {"type": "polygon", "class": "fill", "width": "100%", "height": "100%", "points": [[calc(f"{x} + v / 5"), y] for x, y in TRIANGLE]}
    return {"lumilang": 1, "id": "feather", "classes": {"ink": {"stroke-color": "fg", "stroke-width": 2}, "fill": {"fill-color": "accent"}},
            "root": {"type": "col", "children": [
                {"type": "box", "id": "pad", "width": 300, "height": 40, "drag": {"x": {"set": "v", "min": 0, "max": 100, "step": 1}, "start": "press"}},
                {"type": "shapes", "id": "g", "width": 300, "height": 100, "binding": {"v": {"$": "v"}}, "children": lines + [triangle]}]}}


def build():
    run = subprocess.run([sys.executable, str(ROOT / "plugin" / "host" / "harness.py"), "render", "clock-face", "--android-colour", "--no-tree"],
                         cwd=ROOT, capture_output=True, text=True)
    if run.returncode:
        sys.exit(f"test_line_feather: the 32-bit render build failed: {run.stderr[-300:]}")
    renderer = ROOT / "plugin" / "host" / "build" / "t2" / "t2-clock-face-colour32" / "render"
    if not renderer.exists():
        sys.exit(f"test_line_feather: no {renderer}")
    return renderer


def render(renderer, doc, *args):
    run = subprocess.run([str(renderer), "--size", f"{WIDTH}x{HEIGHT}", "--dpi", "150", "--partial", "--doc", str(doc), *args], capture_output=True, text=True)
    if run.returncode:
        sys.exit(f"test_line_feather: a render exited {run.returncode}: {run.stderr[-300:]}")
    return run.stdout


def region(frame, left, top, right, bottom):
    return b"".join(frame[(row * WIDTH + left) * 3:(row * WIDTH + right) * 3] for row in range(top, bottom))


class Lab:
    def __init__(self, renderer, scratch):
        self.renderer, self.scratch = renderer, scratch
        self.path = scratch / "feather.lumi.json"
        self.path.write_text(json.dumps(document()))
        rows = {}
        for text in render(renderer, self.path, "--state", '{"v": 0}').splitlines():
            if text.startswith("@@W "):
                row = json.loads(text[4:])
                rows[row["name"]] = row
        if "pad" not in rows or "g" not in rows:
            sys.exit("test_line_feather: no pad or group in the tree")
        self.pad, self.group = rows["pad"], rows["g"]

    def box(self, lines):
        row = self.group
        return (row["x"], row["y"], row["x"] + row["w"], row["y"] + 76) if lines else (row["x"] + 150, row["y"] + 78, row["x"] + row["w"], row["y"] + row["h"])

    def drag(self, amount, lines=True):
        """The group's pixels with the finger still down after a drag."""
        y = self.pad["y"] + self.pad["h"] // 2
        move = ["--no-tree", "--state", '{"v": 0}', "--board-loop", "--drag-xy", f"{self.pad['x'] + 5},{y},{self.pad['x'] + self.pad['w'] - 5},{y},12,400,0"]
        render(self.renderer, self.path, *move, "--feather", str(amount), "--raw", str(self.scratch / "d"))
        return region((self.scratch / "d-drag.rgb").read_bytes()[12 * WIDTH * HEIGHT * 3:13 * WIDTH * HEIGHT * 3], *self.box(lines))

    def rest(self, amount, value, lines=True):
        render(self.renderer, self.path, "--no-tree", "--state", json.dumps({"v": value}), "--feather", str(amount), "--raw", str(self.scratch / "r"))
        return region(read_rgb(self.scratch / f"r-{WIDTH}x{HEIGHT}.rgb", WIDTH, HEIGHT), *self.box(lines))


def soft_pixels(group_pixels):
    """Pixels that are neither the background nor the line's own colour: the ramp's."""
    pixels = Counter(group_pixels[offset:offset + 3] for offset in range(0, len(group_pixels), 3))
    solid = {colour for colour, _ in pixels.most_common(2)}
    return sum(count for colour, count in pixels.items() if colour not in solid)


def checks(lab):
    fails = []
    for amount in (1, 50, 100):
        exact = {lab.rest(amount, value) for value in range(FIRST, LAST + 1)}   # the exact frame at each value the drag may reach
        if lab.drag(amount) not in exact:
            fails.append(f"amount {amount}: the lines' moving frame is no fresh frame at v 70..100: their edges are not exact")
    if lab.drag(0) in {lab.rest(0, value) for value in range(FIRST, LAST + 1)}:
        fails.append("amount 0: the lines' moving frame is an exact frame, so the amount changed something at 0")
    if lab.drag(0, lines=False) != lab.drag(100, lines=False):
        fails.append("the triangle differs with the amount on: the amount reaches more than open lines")
    if lab.drag(250) != lab.drag(100):
        fails.append("an amount of 250 draws other than 100: an amount above 100 is not read as 100")
    if lab.rest(0, 90) != lab.rest(100, 90):
        fails.append("at rest amount 0 and 100 draw other pixels")
    ramp = [soft_pixels(lab.rest(amount, 90)) for amount in (1, 25, 50, 100)]
    if not ramp[0] < ramp[1] < ramp[2] < ramp[3]:
        fails.append(f"the soft pixels at amounts 1, 25, 50, 100 are {ramp}: the amount does not narrow the ramp in order")
    return fails, ramp


def main():
    renderer = build()
    with tempfile.TemporaryDirectory() as directory:
        fails, ramp = checks(Lab(renderer, Path(directory)))
    for failure in fails:
        print(f"FAIL {failure}")
    if not fails:
        print(f"ok   amounts 1, 50, 100 draw the fresh frame in motion; soft pixels at 1, 25, 50, 100: {ramp}; 0, 250 and the triangle behave")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
