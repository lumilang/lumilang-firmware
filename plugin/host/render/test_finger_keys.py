"""@req UI-57 - a finger's write reads again only what reads a key it wrote; nothing passed over would have moved.

    python3 plugin/host/render/test_finger_keys.py [RENDER]

RENDER is a tier-2 render binary to try instead of building the tree's.

A page of labels reading keys no finger writes, two equal expressions (one memoised read for both), eight gates on
keys that fell in `v`'s bucket before a drag key had one of its own, a root drag writing `v` and two instances of a
component whose drag writes its own `v` and lights a look on its own `down`.
Each drag runs with --keys-verify, which reads every passed-over property, look and gate condition anyway: @@KEYS must
count passed-over ones and none that moved, and the dragged values must land.
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402

GATE_KEYS = ["c2", "c5", "c17", "c19", "c20", "c27", "c35", "c46"]   # key_bucket() % 7 == v's before drag keys had bucket 0
PAD = {"type": "box", "id": "pad", "width": 300, "height": 40,
       "drag": {"x": {"set": "v", "min": 0, "max": 100, "step": 1}, "start": "press", "pressed": "down"}}
KNOB = {"root": {"type": "row", "children": [
    dict(PAD, id="kpad"), {"type": "label", "id": "kval", "text": {"$": "v", "min": 0, "max": 100, "step": 1}},
    {"type": "box", "id": "lit", "width": 20, "height": 20, "style": {"while": [{"$": "down", "eq": 1, "background_color": "accent"}]}}]}}
DOC = {"lumilang": 1, "id": "fk", "components": {"knob": KNOB}, "root": {"type": "col", "children": [
    PAD, {"type": "label", "id": "val", "text": {"$": "v", "min": 0, "max": 100, "step": 1}},
    {"type": "box", "id": "e1", "height": 4, "width": {"expr": "w + v * 2"}},
    {"type": "box", "id": "e2", "height": 4, "width": {"expr": "w + v * 2"}},
    {"type": "row", "children": [{"type": "label", "text": {"$": f"t{k}", "min": 0, "max": 99, "step": 1}} for k in range(12)]},
    {"type": "row", "children": [{"type": "box", "id": f"g{k}", "width": 8, "height": 8, "hidden": {"expr": f"{n} > 1"}}
                                 for k, n in enumerate(GATE_KEYS)]},
    {"type": "knob", "id": "a"}, {"type": "knob", "id": "b"}]}}
STATE = {"v": 0, "a.v": 0, "b.v": 0, "w": 1, **{f"t{k}": k for k in range(12)}, **{n: 1 for n in GATE_KEYS}}
WANT = 500   # a drag passed over 217-242 before its gates were (main), 644-698 after
ARGS = ["--size", "480x320", "--dpi", "150", "--partial", "--state", json.dumps(STATE)]


def main():
    exe = Path(sys.argv[1]) if len(sys.argv) > 1 else clock_faces_render_binary(ROOT, "480x320")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        doc = Path(tmp) / "fk.lumi.json"
        doc.write_text(json.dumps(DOC))
        r = subprocess.run([str(exe), *ARGS, "--doc", str(doc)], capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"test_finger_keys: the tree render exited {r.returncode}: {r.stderr[-300:]}")
        tree = r.stdout
        rows = [json.loads(m) for m in re.findall(r"^@@W (\{.*\})$", tree, re.M)]
        pads = [r for r in rows if r["name"] in ("pad", "a.kpad", "b.kpad")]
        if len(pads) != 3:
            sys.exit(f"test_finger_keys: want 3 pads in the tree, found {len(pads)}")
        for p in pads:
            y, x0, x1 = p["y"] + p["h"] // 2, p["x"] + 5, p["x"] + p["w"] - 5
            r = subprocess.run([str(exe), *ARGS, "--no-tree", "--doc", str(doc), "--keys-verify",
                                "--drag-xy", f"{x0},{y},{x1},{y},12"], capture_output=True, text=True)
            m = re.search(r"^@@KEYS (\{.*\})$", r.stdout, re.M)
            k = json.loads(m.group(1)) if m else None
            what = f"a drag across {p['name']} at y {y}"
            if r.returncode or not k:
                fails.append(f"{what}: exit {r.returncode}, no @@KEYS")
            elif k["missed"]:
                fails.append(f"{what}: {k['missed']} passed-over properties or looks would have moved")
            elif k["skipped"] < WANT:
                fails.append(f"{what}: {k['skipped']} passed over, want {WANT}: the unread labels and the 8 unread gates on each of 12 writes")
            else:
                print(f"ok   {what}: {k['skipped']} passed over, none would have moved")
    for f in fails:
        print(f"FAIL {f}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
