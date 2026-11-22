#!/usr/bin/env python3
"""A scroll step moves the placed boxes by the offset's change and leaves each where a layout of the same state puts it.

    python3 plugin/host/render/test_scroll_carry.py [case ...]

@req UI-5

Tier 2 (real LVGL, tier 2's `render`). The harness's `--carry-audit` walks a scroller step by step, as a drag or a sweep
does, and after every step lays the tree out in full again from the same state and counts the records the layout
moved (lumilang_tree_carry_audit_debug()). A patch between the script is checked the same way, which is the carry's
premise: the boxes a patch leaves are the layout's fixed point, so the offset's change is all a step has to move.
Pictures are compared too: a scrolled document patched after the scroll shows what the patched state built fresh and
scrolled as far shows.

  flow     a column scroller walked up and down, a patch between (a longer text, a hidden child shown, a width), then walked on
  box      a box scroller whose `at` child stays and whose routed line moves with the box
  row      a row scroller across, and a grid scroller down
  nested   a scroller in a scroller, each walked
  scale    the display scale changed mid-walk (a rebuild with the scroll kept), then walked on
  limits   a column of 760 rows (31,920 px long: an int16 content length holds no more) walked to its end, where a record's box is near the int16 limit
  moves    where scrolling means records go (not where the code puts them): the named ones move by the offset, a box's `at`
           child and a routed line over a flow or a grid stay
  picture  patched after the scroll shows what a fresh build scrolled as far shows

A layout carries what it placed by the offset too (one walk, tree_scroll_carry()), so the audit alone cannot see a wrong
choice of what moves; `moves` holds those choices to the semantics. Controls, each run by changing the walk so (every
control fails the cases named): a box's `at` child carried fails `moves`; a hidden child carried fails `flow` and `scale`;
a routed line over a flow or a grid carried fails `moves`; the scroller's direct children only fail `moves`; taking the
carry out of tree_layout() fails every case but `moves`; a step's distance clamped to 8,192 px fails `limits`.
"""
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, read_rgb, render_at, verdicts  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

WIDTH, HEIGHT = 480, 320
CLASSES = {"card": {"background-color": "surface-2", "padding": "2mm"}}


def rows(count, prefix, **text):
    return [{"type": "row", "id": f"{prefix}{index}", "width": "fill", "class": "card", "children": [
        {"type": "label", "id": f"{prefix}{index}l", "text": text.get("text", f"row {index}")}, {"type": "box", "width": "fill"},
        {"type": "label", "text": "x"}]} for index in range(count)]


def doc(name, root):
    return {"lumilang": 1, "id": name, "classes": CLASSES,
            "root": {"type": "col", "width": "fill", "height": "fill", "padding": 0, "gap": 0, "children": root}}


def label_row(key):
    return {"type": "row", "width": "fill", "class": "card", "children": [{"type": "label", "text": f"{{{key}}}"}]}


FLOW = doc("carry_flow", [{"type": "col", "id": "flow", "width": "fill", "height": "60%", "scroll": "y", "gap": "2mm", "children": [
    label_row("t"),
    {"type": "box", "id": "hb", "width": read("w"), "height": "8mm", "class": "card", "hidden": "{h == 1}"},
    *rows(14, "f"),
    {"type": "label", "id": "hl", "text": "{t}", "hidden": "{h == 1}"},
    *rows(6, "g")]}])
BOX = doc("carry_box", [{"type": "box", "id": "stack", "width": "fill", "height": "60%", "scroll": "y", "children": [
    {"type": "line", "id": "link", "style": {"stroke-color": "accent", "stroke-width": 2}, "route": {"from": "a.s", "to": "b.n"}},
    {"type": "col", "width": "fill", "gap": "2mm", "children": [
        {"type": "box", "id": "a", "width": 60, "height": "8mm", "class": "card"}, *rows(10, "b", text="{t}"),
        {"type": "box", "id": "b", "width": 60, "height": "8mm", "class": "card"}, *rows(8, "c")]},
    {"type": "box", "id": "pin", "width": 40, "height": 40, "at": [90, 50], "style": {"background-color": "accent"}}]}])
CELLS = [{"type": "box", "width": "fill", "height": read("h"), "class": "card", "children": [
    {"type": "label", "text": "{t}"}]} for _ in range(30)]
ROWS = doc("carry_row", [
    {"type": "row", "id": "strip", "width": "fill", "height": "20%", "scroll": "x", "gap": "2mm", "children": [
        {"type": "button", "id": f"s{index}", "width": "24mm", "text": f"chip {index}"} for index in range(12)]},
    {"type": "row", "id": "grid", "width": "fill", "height": "60%", "columns": 2, "gap": "2mm", "scroll": "y", "children": [
        {"type": "line", "id": "gl", "style": {"stroke-color": "accent", "stroke-width": 2}, "route": {"from": "g0.s", "to": "g1.n"}},
        dict(CELLS[0], id="g0"), dict(CELLS[1], id="g1"), *CELLS[2:]]}])
NESTED = doc("carry_nested", [{"type": "col", "id": "outer", "width": "fill", "height": "fill", "scroll": "y", "gap": "2mm", "children": [
    {"type": "row", "id": "inner", "width": "fill", "scroll": "x", "gap": "2mm", "children": [
        {"type": "button", "id": f"n{index}", "width": "24mm", "text": f"chip {index}"} for index in range(12)]},
    {"type": "col", "id": "rooms", "width": "fill", "height": "30mm", "scroll": "y", "gap": "1mm", "children": rows(12, "m")},
    *rows(12, "o"), {"type": "label", "text": "{t}", "height": "40mm"}]}])
LONG = doc("carry_long", [{"type": "col", "id": "long", "width": "fill", "height": "fill", "scroll": "y", "children": [
    {"type": "box", "width": "fill", "height": 32, "class": "card"} for index in range(760)]}])

# the size class: `when` compact (a shorter side under 42 mm; a rescale of 1.3 takes this 480x320 panel there) changes what the scroller holds
CLASS = doc("carry_class", [{"type": "col", "id": "flow", "width": "fill", "height": "60%", "scroll": "y", "gap": "2mm", "children": [
    {"type": "box", "id": "cb", "width": "fill", "height": "8mm", "class": "card", "when": {"compact": {"height": "22mm"}}},
    {"type": "box", "id": "ch", "width": "fill", "height": "6mm", "class": "card", "when": {"compact": {"hidden": True}}},
    *rows(14, "f"), {"type": "box", "id": "cs", "width": "fill", "height": "6mm", "class": "card", "hidden": True, "when": {"compact": {"hidden": False}}},
    *rows(6, "g")]}])
# a snapping pager: a lift sweeps it to the page nearest where the finger's speed would carry it
PAGER = doc("carry_pager", [{"type": "col", "id": "pages", "width": "fill", "height": "fill", "scroll": "y", "scroll-snap": "child", "children": [
    {"type": "box", "width": "fill", "height": "100%", "class": "card", "children": [{"type": "label", "text": f"page {index}"}]} for index in range(6)]}])

SHORT, TALL = {"t": "a", "h": 0, "w": 200}, {"t": "a text long enough to wrap onto a second line of the narrow row", "h": 1, "w": 380}
as_json = json.dumps
# name: (document, first state, script); a leg is a walk or a patch (`state=`) or a rescale
CASES = {
    "flow": (FLOW, SHORT, ["flow=0:300:23", "flow=300:0:31", f"state={as_json(TALL)}", "flow=0:400:37", f"state={as_json(SHORT)}", "flow=400:120:29",
                           f"state={as_json(dict(TALL, w=120))}", "flow=120:0:11"]),
    "box": (BOX, SHORT, ["stack=0:250:17", f"state={as_json(TALL)}", "stack=250:0:19", f"state={as_json(dict(TALL, w=90))}", "stack=0:90:7"]),
    "row": (ROWS, {"t": "c", "h": 40}, ["strip=0:300:13", "grid=0:500:21", f"state={as_json({'t': 'taller cells', 'h': 70})}", "grid=500:0:17", "strip=300:0:9"]),
    "nested": (NESTED, SHORT, ["outer=0:200:19", "inner=0:300:13", "rooms=0:200:11", f"state={as_json(TALL)}", "outer=200:0:23", "rooms=200:0:13", "inner=300:0:7"]),
    "scale": (FLOW, SHORT, ["flow=0:150:30", "scale=1.3", "flow=150:300:30", f"state={as_json(TALL)}", "flow=300:0:50", "scale=0.8", "flow=0:200:40"]),
    "limits": (LONG, {}, ["long=29000:40000:97", "long=31000:20000:101", "long=25000:40000:150"]),
    # the engine's own animation timer: a sweep started as a lift or a focus starts it, run tick by tick, a patch or a rescale in the middle
    "glide": (FLOW, SHORT, ["glide=flow:420", "ticks=flow:96", f"state={as_json(TALL)}", "ticks=flow:96", "glide=flow:60", "ticks=flow:160",
                            f"state={as_json(dict(TALL, w=120))}", "glide=flow:300", "ticks=flow:400"]),
    # a size class that changes in the middle of a sweep: the rebuild takes the scroll kept and the class's patches with it
    "class": (CLASS, SHORT, ["glide=flow:380", "ticks=flow:80", "scale=1.3", "ticks=flow:160", "glide=flow:30", "ticks=flow:64", "scale=1.0",
                             "glide=flow:400", "ticks=flow:48", "scale=1.3", "ticks=flow:400", "flow=0:300:23"]),
    # a finger through the indev: the drag, the lift's snap or overshoot sweep and its ticks (documents px, 480x320)
    "drag": (FLOW, SHORT, ["drag=flow:200,150,200,40,6,500", "drag=flow:200,60,200,260,5,500", "drag=flow:200,260,200,0,8,800"]),
    "snap": (PAGER, {}, ["drag=pages:200,260,200,120,6,900", "drag=pages:200,100,200,240,5,900", "drag=pages:200,250,200,60,5,900"]),
}
FLOORS = {"flow": 40, "box": 25, "row": 40, "nested": 45, "scale": 20, "limits": 60, "glide": 30, "class": 40, "drag": 30, "snap": 30}
# the steps of the animation cases that move the offset: a sweep that never runs checks nothing
MOVED = {"glide": 12, "class": 12, "drag": 6, "snap": 25}


# Where the semantics (not the code) put things: scrolling `scroller` by `offset` moves these records by it on its axis,
# and leaves these where they are (a box's `at` child, a routed line over a flow or a grid).
MOVES = [("flow", TALL, "flow", 40, "y", ["f0", "f0l", "f13", "g0", "g5l"], []),
         ("box", SHORT, "stack", 40, "y", ["link", "a", "b", "b0", "b0l", "c7"], ["pin"]),
         ("row", {"t": "c", "h": 40}, "strip", 40, "x", ["s0", "s11"], []),
         ("row", {"t": "c", "h": 40}, "grid", 40, "y", ["g0", "g1"], ["gl", "s0"]),
         ("nested", SHORT, "outer", 40, "y", ["inner", "n0", "n11", "rooms", "m0", "m11l", "o3", "o3l"], []),
         ("nested", SHORT, "inner", 30, "x", ["n0", "n11"], ["rooms", "m0", "o3"]),
         ("nested", SHORT, "rooms", 30, "y", ["m0", "m11l"], ["inner", "n0", "o3"])]


def boxes(binary, path, state, scroll):
    """Every named record's (x, y) a render of `path` shows, with `scroll` (ID=PX) applied after the build."""
    args = [str(binary), "--size", f"{WIDTH}x{HEIGHT}", "--dpi", "150", "--doc", str(path), "--partial", "--state", json.dumps(state)] + (["--scroll", scroll] if scroll else [])
    ran = subprocess.run(args, capture_output=True, text=True, env={**os.environ, "LUMILANG_THEME": "hearth-dark"})
    if ran.returncode:
        sys.exit(f"render: exit {ran.returncode}\n{ran.stdout[-800:]}\n{ran.stderr[-800:]}")
    found = {}
    for row in re.findall(r"^@@W (\{.*\})$", ran.stdout, re.M):
        record = json.loads(row)
        if record["name"]:
            found[record["name"]] = (record["x"], record["y"])
    return found


def moves(binary, scratch):
    """The failures of the moves: each record named moves by the offset or stays, as scrolling means."""
    fails = 0
    for name, state, scroller, offset, axis, moving, fixed in MOVES:
        path = Path(scratch) / f"{name}.lumi.json"
        path.write_text(json.dumps(CASES[name][0]))
        before, after = boxes(binary, path, state, None), boxes(binary, path, state, f"{scroller}={offset}")
        step = (-offset, 0) if axis == "x" else (0, -offset)
        wrong = []
        for who, want in [(who, step) for who in moving] + [(who, (0, 0)) for who in fixed]:
            got = (after[who][0] - before[who][0], after[who][1] - before[who][1]) if who in before and who in after else None
            if got != want:
                wrong.append(f"{who} {got}")
        print(f"{'ok  ' if not wrong else 'FAIL'} moves {name} {scroller} by {offset} on {axis}: {len(moving)} records move, {len(fixed)} stay"
              + (f"; wrong: {', '.join(wrong)}" if wrong else ""))
        fails += bool(wrong)
    return fails


def carry(binary, document, state, script, scratch, name):
    path = Path(scratch) / f"{name}.lumi.json"
    path.write_text(json.dumps(document))
    ran = render_at(binary, path, WIDTH, HEIGHT, ["--partial", "--ticks", "10", "--state", json.dumps(state), "--carry-audit", "|".join(script)])
    return json.loads(re.search(r"^@@CARRY (\{.*\})$", ran.stdout, re.M).group(1))


def case(binary, name, scratch):
    document, state, script = CASES[name]
    got = carry(binary, document, state, script, scratch, name)
    ok = got["off_steps"] == 0 and got["patch_off"] == 0 and got["steps"] >= FLOORS[name] and got["moved"] >= MOVED.get(name, 0)
    print(f"{'ok  ' if ok else 'FAIL'} {name}: {got['steps']} steps and {got['patches']} patches checked against a full layout, "
          f"{got['off_steps']} steps ({got['off_boxes']} boxes) and {got['patch_off']} patches off it; the offset moved in {got['moved']}")
    return 0 if ok else 1


def picture(binary, scratch):
    """True if each scroller patched after its scroll shows the patched state built fresh and scrolled as far, and the scroll shows."""
    fails = 0
    for name, scroller, offset in (("flow", "flow", 60), ("box", "stack", 75), ("row", "grid", 120), ("nested", "outer", 90)):
        document, state, _ = CASES[name]
        path = Path(scratch) / f"{name}.lumi.json"
        path.write_text(json.dumps(document))
        was, now = json.dumps(state), json.dumps(TALL if name != "row" else {"t": "taller cells", "h": 70})
        scrolled = ["--partial", "--scroll", f"{scroller}={offset}", "--ticks", "60"]
        render_at(binary, path, WIDTH, HEIGHT, scrolled + ["--state", was, "--again", "--again-state", now, "--raw", f"{scratch}/patched"])
        render_at(binary, path, WIDTH, HEIGHT, scrolled + ["--state", now, "--raw", f"{scratch}/fresh"])
        render_at(binary, path, WIDTH, HEIGHT, ["--partial", "--ticks", "60", "--state", now, "--raw", f"{scratch}/unscrolled"])
        patched, fresh, still = (read_rgb(Path(f"{scratch}/{tag}-{WIDTH}x{HEIGHT}.rgb"), WIDTH, HEIGHT) for tag in ("patched", "fresh", "unscrolled"))
        ok = patched == fresh and fresh != still
        print(f"{'ok  ' if ok else 'FAIL'} picture {name}: patched after the scroll {'=' if patched == fresh else '!='} fresh, the scroll {'shows' if fresh != still else 'does not show'}")
        fails += 0 if ok else 1
    return fails


def main(names):
    cases = list(CASES) + ["moves", "picture"]
    if set(names) - set(cases):
        sys.exit(__doc__)
    binary = clock_faces_render_binary(ROOT, f"{WIDTH}x{HEIGHT}")
    fails = steps = 0
    with tempfile.TemporaryDirectory() as scratch:
        for name in cases:
            if names and name not in names:
                continue
            fails += {"picture": picture, "moves": moves}[name](binary, scratch) if name in ("picture", "moves") else case(binary, name, scratch)
            steps += 1
    return verdicts(steps, fails)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
