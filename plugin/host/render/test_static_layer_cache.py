"""@req UI-59 - shapes under a moving one are drawn once into a cached layer and blitted, with the pixels a direct
draw gives (#1660).

    python3 plugin/host/render/test_static_layer_cache.py

The carrier is patbench's radar_sweep_over@3, the radar with its trail over the rings (#1690): 28 static shapes
(the field of view, rings, spokes, rim and marks) under the `tick`-turned trail, beam and blips, one ring's class
reading state so a patch changes the cached layer. The oracle is the same document with a transparent box under the
group: nothing visible, but the group no longer lies over one flat colour, so it draws every shape directly. The
oracle draws the whole frame as one band: a 16-point ring drawn directly in 40-line bands differs at the band seams
from the same ring drawn whole, and the cache draws it whole. Over the first draw, the patch and its frames and 30
steady frames, the banded cached frames must hash as the oracle's, and a steady frame must rasterise exactly the 28
static shapes fewer than the oracle's.
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402

sys.path.insert(0, str(ROOT / "tools"))
import patbench  # noqa: E402

FRAMES = 30


def doc(defeat):
    d = patbench.doc_of("radar_sweep_over", 3)
    d["classes"] = dict(d["classes"], t={"stroke_color": "#d9ffe6", "stroke_width": 1})
    box = d["root"]["children"][0]
    box["children"][0]["children"][1]["class"] = ["ring", {"$": "sel", "eq": 1, "then": "t"}]
    if defeat:
        box["children"].insert(0, {"type": "box", "id": "under", "at": [50, 50], "width": 20, "height": 20})
    return d


STATE = patbench.radar_state(3)


STATIC = 28


def phases(exe, tmp, d, name, partial=True):
    path = Path(tmp) / f"{name}.lumi.json"
    path.write_text(json.dumps(d))
    r = subprocess.run([str(exe), "--size", "480x320", "--dpi", "150", *(["--partial"] if partial else []), "--no-tree",
                        "--state", json.dumps(dict(STATE, sel=0)), "--again-state", json.dumps(dict(STATE, sel=1)), "--doc", str(path),
                        "--phases", str(FRAMES), "--phases-hash"], capture_output=True, text=True)
    line = next((ln for ln in r.stdout.splitlines() if ln.startswith("@@PHASES ")), None)
    if r.returncode or not line:
        sys.exit(f"render --phases ({name}): exit {r.returncode}\n{r.stdout[-800:]}\n{r.stderr[-800:]}")
    return json.loads(line[len("@@PHASES "):])


def main():
    exe = clock_faces_render_binary(ROOT, "480x320")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        cached = phases(exe, tmp, doc(False), "cached")
        whole = phases(exe, tmp, doc(False), "whole", partial=False)
        direct = phases(exe, tmp, doc(True), "direct", partial=False)
    if cached["hash"] != direct["hash"]:
        fails.append(f"the cached group's frames differ from the direct draw's ({cached['hash']} != {direct['hash']})")
    if cached["steady"]["drew"] != FRAMES:
        fails.append(f"{cached['steady']['drew']} of {FRAMES} steady frames drew: nothing was moving")
    spared = (direct["steady_shapes"] - whole["steady_shapes"]) / FRAMES
    if spared != STATIC:
        fails.append(f"a steady frame rasterised {spared:g} shapes fewer than the direct draw, not the {STATIC} static ones")
    for f in fails:
        print("FAIL:", f)
    print(f"static-layer-cache: {3 - len(fails)}/3 checks (cached {whole['steady_shapes']}, "
          f"direct {direct['steady_shapes']} shapes over {FRAMES} frames)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
