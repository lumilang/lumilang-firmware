"""@req UI-66 - a look's move is drawn only while the glass shows its steps: an opacity LVGL skips (LV_OPA_MIN and
under) is not written again, and a move that rests on such a value ends where it stops showing.

    python3 plugin/host/render/test_look_unseen.py

The carrier is the motivating case: ha_concepts' Glass home at 480x320 in its own theme, its light switched off
(`gl.on` 1 -> 0), whose tone layer's background opacity eases out from 71 to 0 over 300 ms; its last steps (2, 1, 0)
draw nothing. Each patch's refreshes are counted and a full redraw after them must find no stale pixel (rendercost's
inval check):
  off   eight refreshes, not ten: the steps under LV_OPA_MIN end the move with no frame of their own
  on    the light switched back on: what the glass shows still arrives, no pixel stale
"""
import json
import re
import subprocess
import tempfile
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, clock_faces_render_binary  # noqa: E402

sys.path.insert(0, str(ROOT / "lumilang"))
import libdoc  # noqa: E402

EX = ROOT / "lumilang" / "examples" / "ha_concepts"
STATE = json.loads((EX / "ha_concepts.state.json").read_text())
THEME = (EX / "ha_concepts-lumen-dark.theme.json").read_text()


def settle(exe, doc, before, after):
    r = subprocess.run([str(exe), "--size", "480x320", "--dpi", "150", "--partial", "--no-tree", "--theme-msg", THEME,
                        "--state", json.dumps(before), "--again-state", json.dumps(after), "--doc", str(doc),
                        "--phases", "2", "--inval"], capture_output=True, text=True)
    m = re.search(r"^@@PHASES (\{.*\})$", r.stdout, re.M)
    if r.returncode or not m:
        sys.exit(f"render: exit {r.returncode}\n{r.stdout[-800:]}\n{r.stderr[-800:]}")
    rows = [json.loads(x) for x in re.findall(r"^@@INV (\{.*\})$", r.stderr, re.M)]
    return sum(1 for x in rows if x["phase"] == 2), json.loads(m.group(1))["stale_px"]


def main():
    exe = clock_faces_render_binary(ROOT, "480x320")
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        doc = libdoc.resolved_path(EX / "ha_concepts-glass-home-480.lumi.json", tmp)
        off = dict(STATE, **{"gl.on": 0})
        for what, a, b, want in (("off", STATE, off, 8), ("on", off, STATE, None)):
            n, stale = settle(exe, doc, a, b)
            print(f"{what}: {n} refreshes, {stale} stale px")
            if stale or (want is not None and n != want):
                fails.append(f"{what}: {n} refreshes (want {want}), {stale} px stale after them")
    for f in fails:
        print("FAIL:", f)
    print(f"look-unseen: {'ok' if not fails else f'{len(fails)} failure(s)'} (off, on)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
