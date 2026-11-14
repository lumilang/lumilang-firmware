"""@req UI-94 - what lies under a moving look is drawn once into PSRAM and blitted under each frame of the move, with
the pixels a direct draw gives.

    python3 plugin/host/render/test_backdrop.py

The carrier is the motivating case itself: ha_concepts' Glass home at 480x320 in its own theme, its light switched
off (`gl.on` 1 -> 0), whose tone layer fades for 300 ms over a translucent platter on a cached glow wall. Each case's
every frame is hashed against the same run with no PSRAM to spare (`--psram-free 0`), which draws directly:
  fade      the copy is drawn once and blitted at every band of the fade; with no PSRAM nothing is copied
  under     a label, then a line, under the tone layer changes 99 ms into the fade: the copy goes stale (a line
            invalidates the screen, not itself, and tells the copy so) and is drawn again
  refused   an ancestor that blends its children (the platter at 95 % opacity): no band starts at the node
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402

sys.path.insert(0, str(ROOT / "lumilang"))
import libdoc  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import read  # noqa: E402

EX = ROOT / "lumilang" / "examples" / "ha_concepts"
STATE = json.loads((EX / "ha_concepts.state.json").read_text())
THEME = (EX / "ha_concepts-lumen-dark.theme.json").read_text()
ARGS = ["--size", "480x320", "--dpi", "150", "--partial", "--no-tree", "--phases", "2", "--phases-hash",
        "--theme-msg", THEME]
UNDER = [{"type": "label", "at": [50, 30], "text": read("t")},
         {"type": "line", "width": "60%", "height": "60%", "at": [50, 50], "stroke-color": "fg", "stroke-width": 3,
          "points": [{"x": "50%", "y": "50%"}, {"x": "50%", "y": "0%"}], "rotate": read("a")}]


def node(n, id_):
    if n.get("id") == id_:
        return n
    for c in n.get("children", []):
        f = node(c, id_)
        if f:
            return f
    return None


def render(exe, tmp, d, name, extra):
    path = Path(tmp) / f"{name}.lumi.json"
    path.write_text(json.dumps(d))
    r = subprocess.run([str(exe), *ARGS, "--doc", str(path), *extra], capture_output=True, text=True)
    line = next((ln for ln in r.stdout.splitlines() if ln.startswith("@@PHASES ")), None)
    if r.returncode or not line:
        sys.exit(f"render ({name}): exit {r.returncode}\n{r.stdout[-800:]}\n{r.stderr[-800:]}")
    return json.loads(line[len("@@PHASES "):])


def main():
    exe = clock_faces_render_binary(ROOT, "480x320")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        base = json.loads(libdoc.resolved_path(EX / "ha_concepts-glass-home-480.lumi.json", tmp).read_text())
        state = dict(STATE, t="Before", a=0)
        off = ["--state", json.dumps(state), "--again-state", json.dumps(dict(state, **{"gl.on": 0}))]

        def pair(name, d, extra):
            return render(exe, tmp, d, name, extra), render(exe, tmp, d, name + "-direct", [*extra, "--psram-free", "0"])

        c, o = pair("fade", base, off)
        if c["hash"] != o["hash"] or c.get("backdrop_fills", 0) != 1 or c.get("backdrop_blits", 0) < c["settle"]["drew"] or o.get("backdrop_blits", 0):
            fails.append(f"fade: same pixels {c['hash'] == o['hash']}, {c.get('backdrop_fills', 0)} copies, "
                         f"{c.get('backdrop_blits', 0)} blits over {c['settle']['drew']} frames, {o.get('backdrop_blits', 0)} with no PSRAM")
        under = json.loads(json.dumps(base))
        pl = node(under["root"], "gl_pl")
        pl["children"][:0] = UNDER
        for what, change in (("label", {"t": "After"}), ("line", {"a": 40})):
            later = ["--again2-state", json.dumps(dict(state, **{"gl.on": 0}, **change)), "--again2-ms", "99"]
            c, o = pair(what, under, [*off, *later])
            if c["hash"] != o["hash"] or c.get("backdrop_fills", 0) < 2:
                fails.append(f"under, {what}: same pixels {c['hash'] == o['hash']}, the copy drawn {c.get('backdrop_fills', 0)} "
                             "time(s), not again")
        refused = json.loads(json.dumps(base))
        node(refused["root"], "gl_pl").setdefault("style", {})["opacity"] = 95
        c, o = pair("refused", refused, off)
        if c["hash"] != o["hash"] or c.get("backdrop_blits", 0):
            fails.append(f"refused: same pixels {c['hash'] == o['hash']}, {c.get('backdrop_blits', 0)} blits under a blended ancestor")
    for f in fails:
        print("FAIL:", f)
    print(f"backdrop: {'ok' if not fails else f'{len(fails)} failure(s)'} (fade, under a label, under a line, refused)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
