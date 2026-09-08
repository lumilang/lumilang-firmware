#!/usr/bin/env python3
"""@req UI-28 - the seconds arc retargets rather than restarting.

    python3 plugin/host/render/test_arc_anim.py

Tier 2 (harness.py render's own binary: real lumilang.c, real LVGL, the real
clock-faces halo.lumi.json - never lvmock, never a bare probe arc). Two
`--again*` retargets are applied to the SAME arc, the second one 400ms into
the first's own 1000ms sweep - genuinely mid-flight, not two calls back to
back at the same instant - and `lv_anim_count_running()` is read after each
(host_render.c's `--anim-count`/`--again2-state`/`--again2-ms`, added for
this requirement). Never more than one animation may be running against the
arc's value at once; that is the whole of what this test asserts.

Tier 1 (test_clock_faces.c) cannot host this assertion at all - it links the
real plug.c against FAKE capabilities and no LVGL whatsoever
(plugin/host/README.md's own tier table), so it has no lv_anim_t to ask
about. This is deliberately a second, small test file rather than a stretch
of test_clock_faces.c that could never actually exercise what it claims to.
"""
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent.parent
HALO = ROOT / "plugin" / "plugins" / "clock-faces" / "halo.lumi.json"

STATE0 = '{"time":"10:20","note":"","lost":0,"ss":0,"mm_n":20,"hh_n":10,"h12m":620}'
STATE1 = '{"time":"10:20","note":"","lost":0,"ss":30,"mm_n":20,"hh_n":10,"h12m":620}'
STATE2 = '{"time":"10:20","note":"","lost":0,"ss":45,"mm_n":20,"hh_n":10,"h12m":620}'


def anim_lines(out):
    got = []
    for ln in out.splitlines():
        if ln.startswith("@@ANIM "):
            got.append(json.loads(ln[len("@@ANIM "):]))
    return got


def main():
    # Build (or reuse) tier 2's real-LVGL binary the ordinary way, so this
    # test never drifts from what `harness.py render` itself links.
    r = subprocess.run([sys.executable, str(ROOT / "plugin" / "host" / "harness.py"),
                        "render", "clock-faces", "--size", "320x240", "--no-tree"],
                       cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"harness.py render clock-faces: {r.returncode}\n{r.stdout}\n{r.stderr}")

    exe = ROOT / "plugin" / "host" / "build" / "t2" / "t2-clock-faces" / "render"
    if not exe.exists():
        sys.exit(f"expected binary not found: {exe}")

    r = subprocess.run([str(exe), "--size", "320x240", "--doc", str(HALO),
                        "--state", STATE0,
                        "--again", "--again-state", STATE1,
                        "--again2-state", STATE2, "--again2-ms", "400",
                        "--anim-count", "--no-tree"],
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"render --anim-count: exit {r.returncode}\n{r.stdout}\n{r.stderr}")

    anims = anim_lines(r.stdout)
    got_after = {a["after"]: a["running"] for a in anims}
    fails = 0

    if got_after.get("again") != 1:
        print(f"FAIL: after the first retarget, running={got_after.get('again')!r}, "
              f"expected 1 (the sweep should have started)")
        fails += 1

    if got_after.get("again2") != 1:
        print(f"FAIL: after a SECOND retarget applied 400ms into the first "
              f"sweep's own 1000ms, running={got_after.get('again2')!r}, "
              f"expected 1 - more than 1 would mean the arc restarted a "
              f"concurrent animation instead of retargeting the one already "
              f"in flight")
        fails += 1

    if fails:
        print(f"arc-anim: {2 - fails}/2 checks, {fails} failures")
        sys.exit(1)
    print("arc-anim: 2/2 checks, 0 failures")
    return 0


if __name__ == "__main__":
    sys.exit(main())
