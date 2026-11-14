"""@req UI-57 - a server's patch reads again only what reads a member it moved; nothing passed over would have moved.

    python3 plugin/host/render/test_server_keys.py [RENDER]

Two server patches after a build (which records what each entry reads), each moving only `note`, under
--keys-verify: each passes over the labels on other keys, and a trend (a sample a patch), a list and a slider never.
A second document holds two image tints on keys of their own, one stated and one absent: both are passed over by each
patch, and neither says it moved.
"""
import json
import re
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary, render_at  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

LABELS = [{"type": "label", "text": {"$": f"t{label}", "min": 0, "max": 99, "step": 1}} for label in range(12)]
ROW = {"type": "label", "width": "fill", "text": read(".area")}
DOC = {"lumilang": 1, "id": "sk", "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {"type": "label", "text": read("note")}, {"type": "row", "children": LABELS},
    {"type": "slider", "width": 200, "value": {"$": "v", "min": 0, "max": 100}},
    {"type": "col", "width": "fill", "height": "hug", "each": {"$": "rows", "limit": 3}, "children": [ROW]},
    {"type": "line", "width": "fill", "height": "fill", "poc-trend": {"value": {"$": "v"}, "min": 0, "max": 100}}]}}
BASE = {"v": 40, "rows": [{"area": "Hall"}, {"area": "Garden"}], **{f"t{label}": label for label in range(12)}}
WANT = 24   # the records whose key shares no bucket with `note` (13 of them), passed over by each of the two patches
TINTS = {"lumilang": 1, "id": "st", "root": {"type": "col", "width": "fill", "height": "fill", "children": [
    {"type": "label", "text": read("note")},
    *({"type": "image", "src": "play", "alt": "Icon", "tint": read(key)} for key in ("hue", "unset"))]}}
# @req UI-60 - what is patched, its document, its state, and the entries two patches pass over (each tint, twice).
CASES = [("the labels", DOC, BASE, WANT), ("an image's tints", TINTS, {"hue": "accent"}, 4)]


def patched(binary, scratch, document, base):
    """@@PHASES of two server patches of `note` after a build, under --keys-verify."""
    path = Path(scratch) / "sk.lumi.json"
    path.write_text(json.dumps(document))
    states = [json.dumps(dict(base, note=note)) for note in "abc"]
    result = render_at(binary, path, 480, 320, ["--partial", "--keys-verify", "--phases", "2", "--state", states[0],
                                                "--again-state", states[1], "--again2-state", states[2], "--again2-ms", "300"])
    return json.loads(re.search(r"^@@PHASES (\{.*\})$", result.stdout, re.M).group(1))


def main():
    binary = Path(sys.argv[1]) if len(sys.argv) > 1 else clock_faces_render_binary(ROOT, "480x320")
    fails = []
    with tempfile.TemporaryDirectory() as scratch:
        for what, document, base, want in CASES:
            phases = patched(binary, scratch, document, base)
            keys = phases.get("keys") or {}
            if phases.get("patch_rebuilt"):
                fails.append(f"{what}: the patch rebuilt the screen")
            if keys.get("missed", 1):
                fails.append(f"{what}: {keys.get('missed')} passed-over entries or looks would have moved")
            if keys.get("skipped", 0) < want:
                fails.append(f"{what}: {keys.get('skipped')} passed over, want {want}: those on keys `note` does not share")
            if not fails:
                print(f"ok   {what}, two server patches of `note`: {keys['skipped']} passed over, none would have moved")
    for fail in fails:
        print(f"FAIL {fail}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
