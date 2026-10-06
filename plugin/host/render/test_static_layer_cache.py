"""@req UI-59 - shapes under a moving one are drawn once into a cached layer and blitted, with the pixels a direct
draw gives (#1660).

    python3 plugin/host/render/test_static_layer_cache.py

The carrier is patbench's static_under_tick: 64 ticks under one wedge `tick` turns, one tick's class reading state so
a patch changes the cached layer. The oracle is the same document with a transparent box under the group: nothing
visible, but the group no longer lies over one flat colour, so it draws every shape directly. Over the first draw,
the patch and its frames and 30 steady frames, both must hash alike, and the cached one must rasterise only the wedge.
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
    d = patbench.doc_of("static_under_tick", 64)
    d["classes"] = dict(d["classes"], t={"stroke_color": "on_accent", "stroke_width": 1})
    page = d["root"]
    page["children"][0]["children"][0]["class"] = ["s", {"$": "sel", "eq": 1, "then": "t"}]
    if defeat:
        page["children"].insert(0, {"type": "box", "id": "under", "at": [50, 50], "width": 20, "height": 20})
    return d


def phases(exe, tmp, d, name):
    path = Path(tmp) / f"{name}.lumi.json"
    path.write_text(json.dumps(d))
    r = subprocess.run([str(exe), "--size", "480x320", "--dpi", "150", "--partial", "--no-tree",
                        "--state", '{"sel": 0}', "--again-state", '{"sel": 1}', "--doc", str(path),
                        "--phases", str(FRAMES), "--phases-hash"], capture_output=True, text=True)
    line = next((ln for ln in r.stdout.splitlines() if ln.startswith("@@PHASES ")), None)
    if r.returncode or not line:
        sys.exit(f"render --phases ({name}): exit {r.returncode}\n{r.stdout[-800:]}\n{r.stderr[-800:]}")
    return json.loads(line[len("@@PHASES "):])


def main():
    exe = clock_faces_render_binary(ROOT, "480x320")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        cached, direct = phases(exe, tmp, doc(False), "cached"), phases(exe, tmp, doc(True), "direct")
    if cached["hash"] != direct["hash"]:
        fails.append(f"the cached group's frames differ from the direct draw's ({cached['hash']} != {direct['hash']})")
    if cached["steady"]["drew"] != FRAMES:
        fails.append(f"{cached['steady']['drew']} of {FRAMES} steady frames drew: nothing was moving")
    per = cached["steady_shapes"] / FRAMES
    if per > 1:
        fails.append(f"a steady frame rasterised {per:.1f} shapes; only the wedge moves")
    if direct["steady_shapes"] <= 5 * max(cached["steady_shapes"], 1):
        fails.append(f"the oracle drew {direct['steady_shapes']} shapes, so it was cached too and proves nothing")
    for f in fails:
        print("FAIL:", f)
    print(f"static-layer-cache: {4 - len(fails)}/4 checks (cached {cached['steady_shapes']}, "
          f"direct {direct['steady_shapes']} shapes over {FRAMES} frames)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
