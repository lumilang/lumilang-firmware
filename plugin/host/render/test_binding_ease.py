#!/usr/bin/env python3
"""A binding's own `ease`, frame by frame. @req UI-49 @req UI-93 @req UI-169

    python3 plugin/host/render/test_binding_ease.py [--print]

A bar bound 0..100 is retargeted 0 -> 50 under each curve and read back at
every 25 ms: the fill's right edge, calibrated against two plain renders,
is the value on screen. Also: no `ease` snaps, a retarget mid-sweep goes on
from where the bar is, `"follow"` sweeps a steady period for that period,
the grey class snaps, sunburst's sixteen eased `levels` run sixteen
animations, two shapes reading one eased name share one, a `height` reading an
eased name moves, sunburst's and espresso's eased sweeps and a shape snapping far from
where it was painted, drawn in the board's partial bands, match a full redraw frame for
frame, a bound `rotate` patches and eases, points reading an eased entry move through
the sweep, and a state change leaves a repeat's instances as a fresh build draws them
(sunburst's sixteen petals). `--print` shows every curve's sequence.

Frames come from lumilang/render_harness (`--state` array, `--step-ms`, every
step applied before the clock reaches `--tick`), which this test does not
build: `python3 lumilang/render_harness/build.py` first.
The grey class and the animation count come from tier 2's `render`.
"""
import json
import math
import os
import re
import sys
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import render_raw, clock_faces_render_binary, ROOT  # noqa: E402

sys.path.insert(0, str(ROOT / "lumilang"))
from displaysim import read_png  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

HARNESS = ROOT / "lumilang" / "render_harness" / "build" / "render_harness"
SUNBURST = ROOT / "lumilang" / "examples" / "sunburst" / "sunburst.lumi.json"
ESPRESSO = ROOT / "lumilang" / "examples" / "espresso" / "espresso.lumi.json"
TURNTABLE = ROOT / "lumilang" / "examples" / "turntable_house" / "turntable_house.lumi.json"
W, H = 320, 240
MS = 400
TICKS = range(0, MS + 51, 25)
CURVES = ("linear", "ease-in", "ease-out", "ease-in-out", "overshoot", "bounce", "step-end")


def bar_doc(ease):
    value = {"$": "v", "min": 0, "max": 100}
    if ease is not None:
        value["ease"] = ease
    bar = {"type": "bar", "value": value, "height": "6mm", "width": "fill"}
    return {"lumilang": 1, "id": "ease",
            "root": {"type": "col", "padding": "3mm", "height": "fill", "width": "fill", "children": [bar]}}


class Bar:
    """Renders through render_harness and reads the bar's value off a row."""

    def __init__(self, tmp):
        self.tmp = Path(tmp)
        self.n = 0
        plain = self.write(bar_doc(None))
        full = self.rows(plain, [{"v": 100}], 0)
        mid = slice(W // 2 * 3, W // 2 * 3 + 3)
        inked = [y for y in range(H) if full[y][mid] != full[0][mid]]
        self.y = (inked[0] + inked[-1]) // 2
        self.ink = bytes(full[self.y][mid])
        lo, hi = (self.edge(self.rows(plain, [{"v": v}], 0)) for v in (20, 80))
        self.scale = (lo, (hi - lo) / 60.0)

    def write(self, doc):
        self.n += 1
        p = self.tmp / f"d{self.n}.lumi.json"
        p.write_text(json.dumps(doc))
        return p

    def rows(self, doc_path, states, tick, step_ms=0):
        self.n += 1
        st, out = self.tmp / f"s{self.n}.json", self.tmp / f"f{self.n}.png"
        st.write_text(json.dumps(states))
        argv = [HARNESS, "--out", out, "--doc", doc_path, "--state", st, "--size", f"{W}x{H}",
                "--step-ms", str(step_ms), "--tick", str(tick)]
        done = run([str(a) for a in argv], capture_output=True, text=True)
        if done.returncode != 0:
            sys.exit(f"render_harness refused ({done.returncode}): {done.stderr}")
        return read_png(out)[2]

    def edge(self, rows):
        row = rows[self.y]
        return max((x for x in range(W) if bytes(row[x * 3:x * 3 + 3]) == self.ink), default=0)

    def value(self, doc_path, states, tick, step_ms=0):
        x0, per = self.scale
        return 20 + (self.edge(self.rows(doc_path, states, tick, step_ms)) - x0) / per


def near(a, b, slack=1.5):
    return abs(a - b) <= slack


def curve_faults(name, seq):
    """What is wrong with one curve's sequence of (tick, value), or []."""
    v = dict(seq)
    mid, end = v[MS // 2], v[MS]
    checks = {
        "linear": near(mid, 25, 2) and near(v[100], 12.5, 2),
        "ease-in": mid < 22,
        "ease-out": mid > 28,
        "ease-in-out": v[100] < 10 and v[300] > 40,
        "overshoot": max(v.values()) > 51.5,
        "bounce": any(near(v[t], 50, 1) and any(v[u] < 48.5 for u in TICKS if t < u < MS)
                      for t in TICKS if t < MS),
        "step-end": all(v[tick] < 1.5 for tick in TICKS if tick < MS),
    }
    faults = [] if checks[name] else [f"{name}: the shape is wrong: {seq}"]
    if not (near(end, 50) and near(v[MS + 50], 50)):
        faults.append(f"{name}: not at 50 by {MS} ms: {seq}")
    return faults


def check_curves(bar, show):
    faults = []
    for c in CURVES:
        doc = bar.write(bar_doc({"timing-function": c, "duration": MS}))
        seq = [(t, round(bar.value(doc, [{"v": 0}, {"v": 50}], t), 1)) for t in TICKS]
        if show:
            print(f"{c:12} " + " ".join(f"{v:5.1f}" for _, v in seq))
        faults += curve_faults(c, seq)
    return faults


def check_snap_and_retarget(bar):
    faults = []
    plain, eased = bar.write(bar_doc(None)), bar.write(bar_doc({"timing-function": "linear", "duration": MS}))
    if not near(bar.value(plain, [{"v": 0}, {"v": 50}], 0), 50):
        faults.append("a bar with no `ease` is not at its target on the first frame")
    if bar.value(eased, [{"v": 0}, {"v": 50}], 0) > 2:
        faults.append("an eased bar is already at its target on the first frame")
    steps = [{"v": 0}, {"v": 50}, {"v": 20}]
    at, after = (bar.value(eased, steps, t, 200) for t in (400, 416))
    if not 15 < at < 35:
        faults.append(f"the second retarget did not land mid-sweep (bar at {at:.1f})")
    if not near(after, at, 2):
        faults.append(f"one frame after a mid-sweep retarget the bar moved {at:.1f} -> "
                      f"{after:.1f}: it restarted instead of going on from where it was")
    return faults


def check_follow(bar):
    doc = bar.write(bar_doc("follow"))
    steps = [{"v": 0}, {"v": 10}, {"v": 20}]
    first, half = bar.value(doc, steps[:2], 1150, 800), bar.value(doc, steps, 2000, 800)
    faults = []
    if not near(first, 10):
        faults.append(f"follow: before two intervals agree it takes the value role "
                      f"(300 ms), so 350 ms in it is at 10, not {first:.1f}")
    if not near(half, 15, 2):
        faults.append(f"follow: halfway through a steady 800 ms period the bar is at "
                      f"{half:.1f}, not halfway from 10 to 20")
    return faults


def check_grey_and_slots(tmp):
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    doc = Path(tmp) / "grey.lumi.json"
    doc.write_text(json.dumps(bar_doc({"timing-function": "linear", "duration": MS})))
    faults = []
    for display, snaps in (("colour", False), ("grey", True)):
        os.environ.update(LUMILANG_THEME_DISPLAY=display)
        at50 = render_raw(exe, tmp, f"{display}50", doc, W, H, ["--state", '{"v":50}', "--tick", "1"])
        mid = render_raw(exe, tmp, f"{display}mid", doc, W, H,
                         ["--state", '{"v":0}', "--again-state", '{"v":50}', "--tick", "100"])
        if (mid == at50) != snaps:
            faults.append(f"{display}: an eased bar 100 ms into its sweep "
                          f"{'is' if mid == at50 else 'is not'} at its target")
    os.environ.pop("LUMILANG_THEME_DISPLAY", None)
    first, second = json.loads(SUNBURST.with_suffix("").with_suffix(".sequence.json").read_text())[:2]
    argv = [exe, "--anim-count", "--no-tree", "--doc", SUNBURST, "--size", f"{W}x{H}",
            "--state", json.dumps(first), "--again-state", json.dumps(second)]
    done = run([str(a) for a in argv], capture_output=True, text=True)
    running = [line for line in done.stdout.splitlines() if line.startswith("@@ANIM")]
    if done.returncode or '"rebuilt":false' not in done.stdout or '"running":16' not in "".join(running):
        faults.append(f"sunburst: a new `levels` should patch and run 16 animations, one per "
                      f"eased slot: exit {done.returncode}, {running}")
    with TemporaryDirectory() as tmp:   # the control: another document is a rebuild, so `rebuilt` false above can fail
        other = Path(tmp) / "other.lumi.json"
        other.write_text('{"lumilang": 1, "id": "other", "root": {"type": "col", "children": [{"type": "text", "text": "other"}]}}')
        built = run([str(a) for a in [exe, "--no-tree", "--doc", SUNBURST, "--size", f"{W}x{H}", "--state", json.dumps(first),
                                      "--again", "--again-doc", other]], capture_output=True, text=True)
        if built.returncode or '"rebuilt":true' not in built.stdout:
            faults.append(f"another document should answer rebuilt true: exit {built.returncode}, {built.stdout[-200:]}")
    return faults


def check_eased_name_in_h(tmp):
    """A `height`-expr reading an eased repeat `binding` name moves with it."""
    doc = Path(tmp) / "hname.lumi.json"
    doc.write_text(json.dumps({"lumilang": 1, "id": "hname", "root": {"type": "row", "children": [
        {"type": "repeat", "count": 2,
         "binding": {"lv": {"$": "levels", "ease": {"timing-function": "linear", "duration": MS}}},
         "children": [{"type": "box", "id": "c", "width": 20, "height": calc("lv * 2")}]}]}}))
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    heights = []
    for tick in (1, MS // 2, MS + 50):
        done = run([str(exe), "--size", f"{W}x{H}", "--doc", str(doc), "--tick", str(tick),
                    "--state", '{"levels":[10,10]}', "--again-state", '{"levels":[40,10]}'],
                   capture_output=True, text=True)
        rows = [json.loads(line[4:]) for line in done.stdout.splitlines() if line.startswith("@@W ")]
        heights.append(next((w["h"] for w in rows if w["name"] == "c_0"), None))
    if heights != [20, 50, 80]:
        return [f"an h reading an eased name should go 20 -> 50 -> 80 over {MS} ms, went {heights}"]
    return []


def check_rebuild_stops_eases(directory):
    """A sweep running when the screen is built again is stopped with the slots the build frees: none runs after it."""
    renderer = clock_faces_render_binary(ROOT, f"{W}x{H}")
    doc, other = Path(directory) / "rebuilt.lumi.json", Path(directory) / "rebuilt-other.lumi.json"
    bar = bar_doc({"timing-function": "linear", "duration": MS})
    bar["root"]["children"].append({"type": "label", "text": "x"})
    doc.write_text(json.dumps(bar))
    bar["root"]["children"][-1]["text"] = "y"   # another document builds the screen again; a state change only patches it
    other.write_text(json.dumps(bar))
    done = run([str(renderer), "--anim-count", "--no-tree", "--doc", str(doc), "--size", f"{W}x{H}", "--state", '{"v":0}',
                "--again-state", '{"v":50}', "--again2-state", '{"v":50}', "--again2-doc", str(other), "--again2-ms", "100"],
               capture_output=True, text=True)
    running = re.findall(r'^@@ANIM \{"after":"(\w+)","running":(\d+)\}$', done.stdout, re.M)
    if done.returncode or running != [("again", "1"), ("again2", "0")]:
        return [f"a screen built again 100 ms into a sweep should leave no animation running: exit {done.returncode}, {running}"]
    return []


def box_doc(doc_id, child):
    return {"lumilang": 1, "id": doc_id, "root": {"type": "box", "width": 100, "height": 100, "children": [child]}}


def jump_doc():
    """A shape whose points and turn both snap far from where they were painted."""
    return box_doc("jump", {"type": "polygon", "width": 100, "height": 100, "rotate": read("a"),
                            "points": [[calc("x"), 10], [calc("x+15"), 10], [calc("x"), 30]]})


def check_partial_matches_full(tmp):
    """A full redraw repaints everything; the bands repaint only what was
    invalidated, so a missed moved-line box leaves a stale pixel here."""
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    faults = []
    jump = Path(tmp) / "jump.lumi.json"
    jump.write_text(json.dumps(jump_doc()))
    still, far = {"x": 10, "a": 0}, {"x": 70, "a": 90}
    cases = [(d, json.loads(d.with_suffix("").with_suffix(".sequence.json").read_text()))
             for d in (SUNBURST, ESPRESSO)] + [(jump, [still, still, far])]
    # a leader line whose edge pixel lv_draw_line drew differently when a band ended on it (#1685, UI-93)
    tt = json.loads(TURNTABLE.with_suffix("").with_suffix(".state.json").read_text())
    cases.append((TURNTABLE, [dict(tt, yaw=198), dict(tt, yaw=200), dict(tt, yaw=200)]))
    for doc, seq in cases:
        args = ["--state", json.dumps(seq[0]), "--again-state", json.dumps(seq[1]),
                "--again2-state", json.dumps(seq[2]), "--again2-ms", "240"]
        for tick in (40, 130, 250, 330, 470, 1300):
            full, bands = (render_raw(exe, tmp, f"{doc.stem}-{tick}-{mode}", doc, W, H,
                                      args + ["--tick", str(tick)] + extra)
                           for mode, extra in (("full", []), ("bands", ["--partial"])))
            if full != bands:
                faults.append(f"{doc.stem}: at {tick} ms the partial-mode frame differs from a full redraw")
    return faults


def eased_points_doc(ease):
    """One repeat instance, two shapes reading `v`: x from an eased entry, y from a plain one."""
    v = {"$": "vs", "ease": ease} if ease else {"$": "vs"}   # write-back: binding
    shape = {"type": "polygon", "width": 100, "height": 100,
             "points": [[calc("v"), calc("y")], [calc("v+15"), calc("y")], [calc("v"), 40]]}
    mark = {"type": "line", "width": 100, "height": 100, "points": [[calc("v"), 60], [calc("v"), 80]]}
    return box_doc("pts", {"type": "repeat", "count": 1, "binding": {"v": v, "y": {"$": "ys"}},
                           "children": [shape, mark]})


def check_eased_points(tmp):
    """Points reading an eased entry are between their ends mid-sweep and at
    the target after it, while a plain entry beside them holds; the two shapes
    reading it share one animation."""
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    move = ["--state", '{"vs":[10],"ys":[10]}', "--again-state", '{"vs":[70],"ys":[10]}']

    def frame(name, ease, *args):
        d = Path(tmp) / f"{name}.lumi.json"
        d.write_text(json.dumps(eased_points_doc(ease)))
        return render_raw(exe, tmp, name, d, W, H, list(args))

    ease = {"timing-function": "linear", "duration": MS}
    start = frame("pts0", None, "--state", '{"vs":[10],"ys":[10]}', "--again-state", '{"vs":[10],"ys":[10]}')
    end = frame("pts1", None, *move)
    faults = []
    if frame("ptsmid", ease, *move, "--tick", str(MS // 2)) in (start, end):
        faults.append("points reading an eased entry are at one of their ends mid-sweep")
    if frame("ptsend", ease, *move, "--tick", str(MS + 50)) != end:
        faults.append("points reading an eased entry are not at the target once the sweep is over")
    counted = run([str(exe), "--anim-count", "--no-tree", "--size", f"{W}x{H}",
                   "--doc", str(Path(tmp) / "ptsend.lumi.json")] + move, capture_output=True, text=True)
    if '"after":"again","running":1}' not in counted.stdout:
        faults.append(f"two shapes reading one eased entry should run one animation: {counted.stdout[-300:]}")
    return faults


def rotate_doc(rotate, points=((50, 10), (90, 50), (50, 90))):
    return box_doc("turn", {"type": "polygon", "width": 100, "height": 100, "points": [list(p) for p in points],
                            "rotate": rotate})


def check_rotate(tmp):
    """A bound `rotate` patches without a rebuild, an eased one is between its
    ends mid-sweep, and 90 degrees is the points turned clockwise. @req UI-50"""
    exe = clock_faces_render_binary(ROOT, f"{W}x{H}")
    move = ["--state", '{"a":0}', "--again-state", '{"a":90}']

    def doc(name, rotate, **kw):
        p = Path(tmp) / f"{name}.lumi.json"
        p.write_text(json.dumps(rotate_doc(rotate, **kw)))
        return p

    def frame(name, rotate, *args, **kw):
        return render_raw(exe, tmp, name, doc(name, rotate, **kw), W, H, list(args))

    at0, at90 = frame("rot0", 0), frame("rot90", 90)
    faults = []
    if at90 != frame("rotturned", 0, points=((90, 50), (50, 90), (10, 50))):
        faults.append("rotate: 90 is not the points turned 90 degrees clockwise about the centre")
    # A patch measures the box as x2 - x1, one less than the build: compare patched with patched.
    patched90 = frame("rotpatched", 90, "--state", '{"z":0}', "--again-state", '{"z":1}',
                      points=((calc("50+z*0"), 10), (90, 50), (50, 90)))
    if frame("rotbound", read("a"), *move, "--tick", "1") != patched90:
        faults.append("a bound rotate did not move to 90 on a new state")
    done = run([str(exe), "--no-tree", "--size", f"{W}x{H}", "--doc", str(doc("rotdoc", read("a")))]
               + move, capture_output=True, text=True)
    if '"rebuilt":false' not in done.stdout:
        faults.append(f"a bound rotate rebuilt the tree on a state change: {done.stdout[-200:]}")
    eased = {"$": "a", "ease": {"timing-function": "linear", "duration": MS}}
    if frame("rotmid", eased, *move, "--tick", str(MS // 2)) in (at0, at90):
        faults.append("an eased rotate is at one of its ends mid-sweep")
    if frame("rotend", eased, *move, "--tick", str(MS + 50)) != patched90:
        faults.append("an eased rotate is not at 90 once its sweep is over")
    return faults


PETALS = 16
PETAL_COLOUR = (0xA6, 0xBA, 0xFF)   # sunburst's `fill-color`
PETAL_SPREAD = 12                   # per channel: what the soft edge and the 565 panel move it by
PETAL_MIN_PIXELS = 150              # of a petal's ~460 at 320x240: an edge bleeding into the next sector stays under it


def petal_pixels(frame):
    """The (x, y) of every pixel of `frame` in the petals' colour."""
    return [(pixel % W, pixel // W) for pixel in range(len(frame) // 3)
            if all(abs(frame[pixel * 3 + channel] - PETAL_COLOUR[channel]) < PETAL_SPREAD for channel in range(3))]


def petals_drawn(inked, centre):
    """Of the sixteen sectors round `centre` (the petals are 360 / 16 degrees apart), how many hold a petal's pixels."""
    sectors = [0] * PETALS
    for x, y in inked:
        sectors[round(math.degrees(math.atan2(y - centre[1], x - centre[0])) / (360 / PETALS)) % PETALS] += 1
    return sum(count >= PETAL_MIN_PIXELS for count in sectors)


def without_ease(node):
    """`node` with every `ease` key taken out."""
    if isinstance(node, dict):
        return {key: without_ease(value) for key, value in node.items() if key != "ease"}
    return [without_ease(item) for item in node] if isinstance(node, list) else node


def check_repeat_patch(directory):
    """A state change reaches each instance of a repeat with its own `i` and the repeat's `total`: once its sweeps are
    over, sunburst patched from one `levels` reading to the next is the frame that reading builds fresh, with its
    sixteen petals, whether `levels` eases or snaps. @req UI-169"""
    renderer = clock_faces_render_binary(ROOT, f"{W}x{H}")
    faults = []
    plain = Path(directory) / "plain.lumi.json"
    plain.write_text(json.dumps(without_ease(json.loads(SUNBURST.read_text()))))
    first, second = json.loads(SUNBURST.with_suffix("").with_suffix(".sequence.json").read_text())[:2]
    for doc in (SUNBURST, plain):
        settled = ["--tick", str(MS * 4)]
        fresh = render_raw(renderer, directory, f"{doc.stem}-fresh", doc, W, H, ["--state", json.dumps(second)] + settled)
        patched = render_raw(renderer, directory, f"{doc.stem}-patched", doc, W, H,
                             ["--state", json.dumps(first), "--again-state", json.dumps(second)] + settled)
        inked = petal_pixels(fresh)
        centre = (sum(x for x, _ in inked) / len(inked), sum(y for _, y in inked) / len(inked)) if inked else (W / 2, H / 2)
        counts = (petals_drawn(inked, centre), petals_drawn(petal_pixels(patched), centre))   # fresh first: it shows the count can read sixteen
        if patched != fresh or counts != (PETALS, PETALS):
            faults.append(f"{doc.stem}: patched to a new `levels` it draws {counts[1]} of {PETALS} petals (built fresh {counts[0]})")
    return faults


def main():
    if not HARNESS.exists():
        sys.exit(f"build {HARNESS.name} first: python3 lumilang/render_harness/build.py")
    with TemporaryDirectory() as tmp:
        bar = Bar(tmp)
        faults = check_curves(bar, "--print" in sys.argv)
        faults += check_snap_and_retarget(bar) + check_follow(bar) + check_grey_and_slots(tmp)
        faults += check_eased_name_in_h(tmp) + check_partial_matches_full(tmp) + check_rotate(tmp)
        faults += check_eased_points(tmp) + check_repeat_patch(tmp)
        faults += check_rebuild_stops_eases(tmp)
    print("".join(f"FAIL: {f}\n" for f in faults) + f"binding-ease: {len(faults)} failure(s)")
    return int(bool(faults))


if __name__ == "__main__":
    sys.exit(main())
