#!/usr/bin/env python3
"""A state read in pieces and patched as trees draws what its text draws.
@req CAP-6

    python3 plugin/host/render/test_state_tree.py

lumilang-remote reads a state in esp-mqtt's pieces and merges each patch into
it as parsed trees; no text of either exists. tier 2's `render` does the same
with `--patch`/`--again-patch`. Each case here is two frames that must be the
same pixels: the merged state handed over as text, and the same state built
from pieces and merged as trees - through a first render, and through the
patch in place a second state takes (value-only, and one that rebuilds).
"""
import json
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import render_binary, render_raw, differing_pixels, ROOT  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

W, H = 480, 320
HEATPUMP = ROOT / "lumilang" / "examples" / "heatpump" / "heatpump.lumi.json"
SCENARIOS = ROOT / "panel" / "test" / "lvglcmp" / "scenarios.json"
DOC = {"lumilang": 1, "id": "tree", "root": {
    "type": "col", "width": "fill", "height": "fill", "padding": "3mm", "children": [
        {"type": "label", "id": "t", "text": read("time")},
        {"type": "bar", "id": "b", "width": "fill", "height": 8,
         "value": {"$": "level", "min": 0, "max": 100}, "hidden": read("shown", eq=0)},
        {"type": "label", "id": "n", "text": read("note")}]}}


def merged(state, patch):
    out = dict(state)
    for k, v in patch.items():
        if v is None:
            out.pop(k, None)
        else:
            out[k] = v
    return out


def main():
    exe = render_binary(ROOT, "clock-faces", f"{W}x{H}")
    heat = next(s for s in json.loads(SCENARIOS.read_text())["scenarios"]
                if s["id"] == "example-heatpump")
    heat_state = json.loads(heat["state"])
    heat_patch = {"inside_txt": "21.4°", "flow": 55, "flow_txt": "55.0°",
                  "state_note_txt": None, "cop_txt": "3.9"}
    small = {"time": "10:20", "level": 30, "shown": 1, "note": "a \"quoted\" é"}
    cases = [
        ("heatpump, a value patch", HEATPUMP, heat_state, heat_patch),
        ("a patch that hides the bar", None, small, {"shown": 0, "note": None, "time": "11:00"}),
        ("a patch that adds and replaces", None, small, {"level": 80, "extra": [1, {"x": 2}]}),
    ]
    bad = 0
    with TemporaryDirectory() as tmp:
        doc_file = Path(tmp) / "tree.lumi.json"
        doc_file.write_text(json.dumps(DOC))
        for i, (name, doc, state, patch) in enumerate(cases):
            doc = doc or doc_file
            want = merged(state, patch)
            s, p, m = json.dumps(state), json.dumps(patch), json.dumps(want)
            text = render_raw(exe, tmp, f"text{i}", doc, W, H, ["--state", m])
            tree = render_raw(exe, tmp, f"tree{i}", doc, W, H, ["--state", s, "--patch", p])
            again_text = render_raw(exe, tmp, f"at{i}", doc, W, H,
                                    ["--state", s, "--again", "--again-state", m])
            again_tree = render_raw(exe, tmp, f"ap{i}", doc, W, H,
                                    ["--state", s, "--patch", "{}", "--again", "--again-patch", p])
            for what, a, b in (("rendered", text, tree), ("patched in place", again_text, again_tree)):
                diff = differing_pixels(a, b, W, H)
                ok = not diff and a == b
                bad += not ok
                print(f"{'ok  ' if ok else 'FAIL'} {name}, {what}: "
                      f"{'same pixels' if ok else f'{len(diff)} pixels differ'}")
            moved = differing_pixels(text, render_raw(exe, tmp, f"base{i}", doc, W, H, ["--state", s]), W, H)
            bad += not moved
            print(f"{'ok  ' if moved else 'FAIL'} {name}: the patch moved {len(moved)} pixels")
    print(f"\n{bad} of {len(cases) * 3} checks failed" if bad else f"\nall {len(cases) * 3} checks pass")
    return int(bad > 0)


if __name__ == "__main__":
    sys.exit(main())
