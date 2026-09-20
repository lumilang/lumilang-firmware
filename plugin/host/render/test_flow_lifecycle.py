#!/usr/bin/env python3
"""@req UI-36 - a flow line's own lv_anim_t must not survive its screen.

    python3 plugin/host/render/test_flow_lifecycle.py

Issue #739 / PR #742: line_flow_run() keys its animation on the heap-allocated
line_draw_t*, not the lv_obj_t the line actually renders through, so LVGL's
own delete-time animation cleanup (which matches on the object being deleted)
never touches it. free_line_draw() has to cancel that animation itself before
freeing the struct it targets. This reproduces the exact swap #739 found: a
document with an active flow line (espresso), replaced by a different
document (bar-progress) the way any ordinary redraw does, then ticked past
where the stale callback would run against freed memory.

Needs valgrind, which is a lab tool, not a CI one - neither GitHub Actions
runner pool carries it (plugin/test/lvglcmp/suite.py's need_valgrind() is the
same story, same reason). This test skips itself, loudly, where valgrind is
not on PATH, rather than silently passing.
"""
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, render_binary  # noqa: E402

DOC = ROOT / "lumilang" / "examples" / "espresso" / "espresso.lumi.json"
STATE = ROOT / "lumilang" / "examples" / "espresso" / "espresso.state.json"
AGAIN_DOC = ROOT / "lumilang" / "examples" / "bar-progress" / "bar-progress.lumi.json"


def main():
    if not shutil.which("valgrind"):
        print("flow lifecycle: SKIP (no valgrind on PATH - a lab has one, "
              "neither CI runner pool does; see plugin/test/lvglcmp/suite.py)")
        return 0

    exe = render_binary(ROOT, "calculator", "320x240")
    cmd = ["valgrind", "--track-origins=yes", "--error-exitcode=99", str(exe),
           "--size", "320x240", "--tick", "20000", "--no-tree",
           "--doc", str(DOC), "--state", STATE.read_text(),
           "--again-doc", str(AGAIN_DOC), "--again"]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode == 99:
        print("FAIL: valgrind found errors rendering a flow line across a "
              "screen swap (#739's exact mechanism):\n")
        print(r.stderr)
        return 1
    if r.returncode != 0:
        sys.exit(f"render (under valgrind): exit {r.returncode}\n{r.stdout}\n{r.stderr}")

    print("flow lifecycle: 1/1 ok (valgrind clean across a flow line's screen swap)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
