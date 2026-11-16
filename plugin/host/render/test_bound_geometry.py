#!/usr/bin/env python3
"""`at`, `width` and `height` follow state without a rebuild. @req UI-55

    python3 plugin/host/render/test_bound_geometry.py

Tier 2 (real LVGL, tier 2's `render`): a document is rendered with one
state, patched with a second (`--again-state`), and its tree dump read. The
patch must not rebuild (`@@AGAIN rebuilt:false`), and every bound geometry
must sit where the second state puts it: a `%` width of its parent's
content box, an `at` from an `expr` and from a `$`, an eased `at` angle
midway through its sweep, each `repeat` instance from its own `i`, and a
`%` child re-sized when its parent's bound width moves it, and a `%` child a
flip shows, sized against its parent as a fresh build sizes it (UI-15).
"""
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

SIZE = "320x240"

DOC = {"lumilang": 1, "id": "geo", "root": {"type": "col", "padding": 0, "gap": 0, "children": [
    {"type": "box", "id": "track", "width": read("tw"), "height": 100, "padding": 0, "children": [
        {"type": "box", "id": "fill", "height": calc("20% + 2"), "width": calc("vol * 1%")},
        {"type": "box", "id": "thumb", "width": 10, "height": 10, "at": {"x": calc("vol"), "y": 50}},
        {"type": "box", "id": "late", "width": calc("vol * 1%"), "height": calc("10% + 1"), "hidden": calc("show < 1")},
        {"type": "box", "id": "dot", "width": 10, "height": 10,
         "at": {"radius": read("r"),
                "angle": {"expr": "a", "ease": {"duration": 400, "timing-function": "linear"}}}}]},
    {"type": "box", "id": "ring", "width": 200, "height": 100, "padding": 0, "children": [
        {"type": "repeat", "count": 4, "children": [
            {"type": "box", "id": "app", "width": 10, "height": 10,
             "at": {"radius": 40, "angle": calc("i*360/total + spin")}}]}]}]}}

A = {"tw": 200, "vol": 25, "r": 40, "a": 0, "spin": 0, "show": 0}
B = {"tw": 200, "vol": 75, "r": 40, "a": 90, "spin": 90, "show": 0}
C = {"tw": 100, "vol": 75, "r": 40, "a": 0, "spin": 0, "show": 0}


def render(tmp, doc, state, again=None, tick=1000):
    """(the @@AGAIN record or None, {name: widget}) of one render."""
    exe = clock_faces_render_binary(ROOT, SIZE)
    path = Path(tmp) / "geo.lumi.json"
    path.write_text(json.dumps(doc))
    argv = [str(exe), "--size", SIZE, "--doc", str(path), "--state", json.dumps(state), "--tick", str(tick)]
    if again is not None:
        argv += ["--again", "--again-state", json.dumps(again)]
    r = subprocess.run(argv, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"render: exit {r.returncode}\n{r.stdout}\n{r.stderr}")
    widgets, record = {}, None
    for line in r.stdout.splitlines():
        if line.startswith("@@AGAIN "):
            record = json.loads(line[len("@@AGAIN "):])
        elif line.startswith("@@W "):
            w = json.loads(line[4:])
            widgets[w["name"]] = w
    return record, widgets


def centre(w):
    return (w["x"] + w["w"] / 2, w["y"] + w["h"] / 2)


def near(a, b, tol=1.0):
    return abs(a - b) <= tol


def another_document_rebuilds(tmp):
    """The control for the `rebuilt` false checks: another document after geo is a rebuild, so they can fail."""
    other = Path(tmp) / "other.lumi.json"
    other.write_text('{"lumilang": 1, "id": "other", "root": {"type": "col", "children": [{"type": "text", "text": "other"}]}}')
    built = subprocess.run([str(clock_faces_render_binary(ROOT, SIZE)), "--size", SIZE, "--doc", str(Path(tmp) / "geo.lumi.json"),
                            "--state", json.dumps(A), "--again", "--again-doc", str(other)], capture_output=True, text=True)
    again = next((json.loads(line[8:]) for line in built.stdout.splitlines() if line.startswith("@@AGAIN ")), None)
    return (built.returncode == 0 and again is not None and again.get("rebuilt") is True,
            f"another document answers rebuilt true (exit {built.returncode}, {again})")


def main():
    import math
    import tempfile
    fails = []

    def check(ok, what):
        print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
        if not ok:
            fails.append(what)

    with tempfile.TemporaryDirectory() as tmp:
        _, w = render(tmp, DOC, A)
        check(w["fill"]["w"] == 50, f"a `%` width is of the parent's content box at build (fill w {w['fill']['w']}, want 50)")
        check(w["fill"]["h"] == 22, f"a `%` height mixes with pixels (fill h {w['fill']['h']}, want 22)")
        check(near(centre(w["thumb"])[0], 50), f"`at` reads state at build (thumb cx {centre(w['thumb'])[0]})")

        rec, w = render(tmp, DOC, A, B)
        check(rec is not None and rec.get("rebuilt") is False, f"a new state patches, no rebuild ({rec})")
        check(*another_document_rebuilds(tmp))
        check(w["fill"]["w"] == 150, f"the patched `%` width (fill w {w['fill']['w']}, want 150)")
        check(near(centre(w["thumb"])[0], 150), f"the patched `at` (thumb cx {centre(w['thumb'])[0]}, want 150)")
        dx, dy = centre(w["dot"])
        check(near(dx, 100) and near(dy, 90), f"a `$` radius with a settled eased angle (dot {dx},{dy}, want 100,90)")
        for i in range(4):
            ax, ay = centre(w[f"app_{i}"])
            ang = math.radians(i * 90 + 90)
            want = (100 + 80 * math.cos(ang), 100 + 50 + 40 * math.sin(ang))
            check(near(ax, want[0]) and near(ay, want[1]), f"repeat instance {i} placed from its own i ({ax},{ay}, want {want})")

        _, w = render(tmp, DOC, A, B, tick=200)
        dx, dy = centre(w["dot"])
        want = (100 + 80 * math.cos(math.radians(45)), 50 + 40 * math.sin(math.radians(45)))
        check(near(dx, want[0], 2) and near(dy, want[1], 2), f"an eased `at` angle is midway at 200 of 400 ms ({dx},{dy}, want {want})")

        rec, w = render(tmp, DOC, A, dict(B, show=1))
        late = w.get("late", {})
        check(rec is not None and rec.get("rebuilt") is False and late.get("w") == 150 and late.get("h") == 11,
              f"a `%` box a flip shows is sized as a build sizes it, with no rebuild ({rec}, late {late.get('w')}x{late.get('h')}, want 150x11)")

        rec, w = render(tmp, DOC, B, C)
        check(rec is not None and rec.get("rebuilt") is False, "a parent's bound width patches")
        check(w["track"]["w"] == 100 and w["fill"]["w"] == 75,
              f"a `%` child follows its parent's patched width (track {w['track']['w']}, fill {w['fill']['w']}, want 100, 75)")
        cx = centre(w["thumb"])[0] - w["track"]["x"]
        check(near(cx, 75), f"and so does its `at` child (thumb cx {cx} in the track, want 75)")

    print(f"UI-55: {len(fails)} failure(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
