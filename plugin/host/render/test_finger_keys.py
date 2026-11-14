"""@req UI-57 - a finger's write reads again only what reads a key it wrote; nothing passed over would have moved.

    python3 plugin/host/render/test_finger_keys.py [RENDER]

RENDER is a tier-2 render binary to try instead of building the tree's.

A page of labels reading keys no finger writes, two equal expressions (one memoised read for both), eight gates on
keys that fell in `v`'s bucket before a drag key had one of its own, a root drag writing `v` and two instances of a
component whose drag writes its own `v` and lights a look on its own `down`.
Each drag runs with --keys-verify, which reads every passed-over property, look and gate condition anyway: @@KEYS must
count passed-over ones and none that moved, and the dragged values must land. A drag held far past the end of its track
writes the same value again: only the writes that reach the end read anything, the rest pass over nothing.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc, read  # noqa: E402

GATE_KEYS = ["c2", "c5", "c17", "c19", "c20", "c27", "c35", "c46"]   # key_bucket() % 7 == v's before drag keys had bucket 0
PAD = {"type": "box", "id": "pad", "width": 300, "height": 40,
       "drag": {"x": {"set": "v", "min": 0, "max": 100, "step": 1}, "start": "press", "pressed": "down"}}
KNOB = {"root": {"type": "row", "children": [
    dict(PAD, id="kpad"), {"type": "label", "id": "kval", "text": {"$": "v", "min": 0, "max": 100, "step": 1}},
    {"type": "box", "id": "lit", "width": 20, "height": 20, "style": {"while": [{"state": read("down", eq=1), "background-color": "accent"}]}}]}}
DOC = {"lumilang": 1, "id": "fk", "components": {"knob": KNOB}, "root": {"type": "col", "children": [
    PAD, {"type": "label", "id": "val", "text": {"$": "v", "min": 0, "max": 100, "step": 1}},
    {"type": "box", "id": "e1", "height": 4, "width": calc("w + v * 2")},
    {"type": "box", "id": "e2", "height": 4, "width": calc("w + v * 2")},
    {"type": "row", "children": [{"type": "label", "text": {"$": f"t{k}", "min": 0, "max": 99, "step": 1}} for k in range(12)]},
    {"type": "row", "children": [{"type": "box", "id": f"g{k}", "width": 8, "height": 8, "hidden": calc(f"{n} > 1")}
                                 for k, n in enumerate(GATE_KEYS)]},
    {"type": "knob", "id": "a"}, {"type": "knob", "id": "b"}]}}
STATE = {"v": 0, "a.v": 0, "b.v": 0, "w": 1, **{f"t{k}": k for k in range(12)}, **{n: 1 for n in GATE_KEYS}}
WRITES = 12   # a 12-frame drag across a pad writes its value on every frame
# What reads which keys, entry by entry, as DOC is built: a write passes over every entry reading none of its keys.
READERS = [("val", {"v"}), ("e1", {"w", "v"}), ("e2", {"w", "v"})] + [(f"t{k}", {f"t{k}"}) for k in range(12)] \
    + [(f"g{k}", {n}) for k, n in enumerate(GATE_KEYS)] \
    + [(f"{knob}.{entry}", {f"{knob}.{key}"}) for knob in ("a", "b") for entry, key in (("kval", "v"), ("lit", "down"))]


def passed_over(pad_name):
    """The entries one drag on `pad_name` passes over: each of WRITES writes reads none of them (#4154)."""
    scope = pad_name.rpartition(".")[0]
    written = {f"{scope}.{key}" if scope else key for key in ("v", "down")}
    return WRITES * sum(not keys & written for _, keys in READERS)
HELD_AT_MOST = 125   # past the track's end 2 of 12 writes move a key (92 passed over); reading all twelve passes over 552
ARGS = ["--size", "480x320", "--dpi", "150", "--partial", "--state", json.dumps(STATE)]


def drag_keys(renderer, doc, x0, y, x1):
    """(exit code, @@KEYS) of a 12-frame drag from x0 to x1 at y with every passed-over entry read anyway."""
    result = subprocess.run([str(renderer), *ARGS, "--no-tree", "--doc", str(doc), "--keys-verify",
                            "--drag-xy", f"{x0},{y},{x1},{y},12"], capture_output=True, text=True)
    found = re.search(r"^@@KEYS (\{.*\})$", result.stdout, re.M)
    return result.returncode, json.loads(found.group(1)) if found else None


def check_across(renderer, doc, pad, fails):
    """A drag across a pad: every unread entry passed over, none that would have moved."""
    y, x0, x1 = pad["y"] + pad["h"] // 2, pad["x"] + 5, pad["x"] + pad["w"] - 5
    code, keys = drag_keys(renderer, doc, x0, y, x1)
    what = f"a drag across {pad['name']} at y {y}"
    if code or not keys:
        fails.append(f"{what}: exit {code}, no @@KEYS")
    elif keys["missed"]:
        fails.append(f"{what}: {keys['missed']} passed-over properties or looks would have moved")
    elif keys["skipped"] != passed_over(pad["name"]):
        fails.append(f"{what}: {keys['skipped']} passed over, want {passed_over(pad['name'])}: each entry reading no key it"
                     f" writes, once on each of {WRITES} writes")
    else:
        print(f"ok   {what}: {keys['skipped']} passed over, none would have moved")


def check_held(renderer, doc, pad, fails):
    """A drag held far past the track's end: the writes that move no key read nothing."""
    y, x1 = pad["y"] + pad["h"] // 2, pad["x"] + pad["w"] - 5
    code, keys = drag_keys(renderer, doc, pad["x"] + 5, y, x1 + 1500)
    what = f"a drag held past the end of {pad['name']}"
    if code or not keys:
        fails.append(f"{what}: exit {code}, no @@KEYS")
    elif keys["missed"] or keys["skipped"] > HELD_AT_MOST:
        fails.append(f"{what}: {keys['skipped']} passed over (at most {HELD_AT_MOST}), {keys['missed']} would have moved: a write that moves no key reads nothing")
    else:
        print(f"ok   {what}: {keys['skipped']} passed over, the writes that moved no key read nothing")


def main():
    renderer = Path(sys.argv[1]) if len(sys.argv) > 1 else clock_faces_render_binary(ROOT, "480x320")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "fk.lumi.json"
        doc.write_text(json.dumps(DOC))
        first = subprocess.run([str(renderer), *ARGS, "--doc", str(doc)], capture_output=True, text=True)
        if first.returncode:
            sys.exit(f"test_finger_keys: the tree render exited {first.returncode}: {first.stderr[-300:]}")
        tree = first.stdout
        rows = [json.loads(m) for m in re.findall(r"^@@W (\{.*\})$", tree, re.M)]
        pads = [r for r in rows if r["name"] in ("pad", "a.kpad", "b.kpad")]
        if len(pads) != 3:
            sys.exit(f"test_finger_keys: want 3 pads in the tree, found {len(pads)}")
        for pad in pads:
            check_across(renderer, doc, pad, fails)
        check_held(renderer, doc, next(found for found in pads if found["name"] == "pad"), fails)
    for f in fails:
        print(f"FAIL {f}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
