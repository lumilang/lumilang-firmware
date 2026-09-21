#!/usr/bin/env python3
"""@req UI-43 - a `line`'s dynamic point-expressions (`ld->pt_expr`) and, for
a tick-referencing one, its own `lv_anim_t` (`line_pt_expr_run()`) must not
survive the `line_draw_t` they belong to - the exact #739/#742 lifecycle
class `test_flow_lifecycle.py` already guards for `flow`, applied to this
struct's newest fields.

    python3 plugin/host/render/test_pt_expr_lifecycle.py

Renders `tank-fill.lumi.json` (a tick-driven point-expression, so
`line_pt_expr_run()`'s animation is actually running), swaps to a document
with no `line` at all, and ticks well past the swap - under valgrind, the
same shape `test_flow_lifecycle.py` uses and for the identical reason: a
dangling animation callback reads/writes `ld->pt_expr` after `free_line_draw()`
has freed it if the teardown ever misses one of the two allocations this
struct now owns (the anim itself, and `ld->pt_expr` - `free_line_draw()`'s
own comment names both).

Needs valgrind - a lab tool, not a CI one; skips itself, loudly, if it is
not on PATH.
"""
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, render_binary  # noqa: E402

DOC = ROOT / "lumilang" / "examples" / "tank-fill" / "tank-fill.lumi.json"
STATE = ROOT / "lumilang" / "examples" / "tank-fill" / "tank-fill.state.json"
AGAIN_DOC = ROOT / "lumilang" / "examples" / "bar-progress" / "bar-progress.lumi.json"


def main():
    if not shutil.which("valgrind"):
        print("pt_expr lifecycle: SKIP (no valgrind on PATH - a lab has "
             "one, neither CI runner pool does)")
        return 0

    exe = render_binary(ROOT, "calculator", "320x240")
    cmd = ["valgrind", "--track-origins=yes", "--error-exitcode=99", str(exe),
           "--size", "320x240", "--tick", "20000", "--no-tree",
           "--doc", str(DOC), "--state", STATE.read_text(),
           "--again-doc", str(AGAIN_DOC), "--again"]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode == 99:
        print("FAIL: valgrind found errors rendering a tick-driven "
             "point-expression line across a screen swap:\n")
        print(r.stderr)
        return 1
    if r.returncode != 0:
        sys.exit(f"render (under valgrind): exit {r.returncode}\n{r.stdout}\n{r.stderr}")

    print("pt_expr lifecycle: 1/1 ok (valgrind clean across a point-expression "
         "line's screen swap)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
