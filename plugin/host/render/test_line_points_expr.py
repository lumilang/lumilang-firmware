#!/usr/bin/env python3
"""@req UI-43 - a `line.points` coordinate written as `{"expr":...}` is
classified into exactly one of three re-evaluation triggers, and each one
actually behaves the way its own trigger says it should - not argued from
reading the code, the same black-box pixel-diff shape
`test_needle_anim.py`/`test_arc_anim.py` already use for an animated line.

    python3 plugin/host/render/test_line_points_expr.py

`lumilang/fixtures/line_points_expr.lumi.json` stacks three `line` nodes, one
per trigger, each a thin horizontal band so the three never share a pixel
row:

  - `t_static`   y = `20+i*30` (pure `i` - no `tick`, no named binding)
  - `t_tick`     y = `50+25*sin((tick%2000)/2000*360)` (`tick` only)
  - `t_bound`    y = `lvl` (a named binding only, never `tick`)
  - `t_progress` y = `50+25*progress` on a `repeat` block with `period: 2000`
                 (UI-44) - `progress`, never the literal token `tick`,
                 so `uses_tick` alone would miss it (line_pt_note_dynamic()'s
                 own progress check, lumilang_build.inc, is what this row
                 actually exercises)

Three renders at every combination of {tick 0, tick 1500} x {lvl 30, lvl 70}
that isolates one axis at a time (A: tick=0/lvl=30, B: tick=1500/lvl=30,
C: tick=0/lvl=70) let each row be asked its own yes/no question:
`t_static` must equal both B and C (moves for neither); `t_tick`/`t_progress`
must differ from A only in the B comparison (tick moves them, `lvl` does
not); `t_bound` must differ from A only in the C comparison (`lvl` moves
it, tick does not).
"""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, render_binary, render_raw  # noqa: E402

DOC = ROOT / "lumilang" / "fixtures" / "line_points_expr.lumi.json"
W, H = 240, 280
# Each `line`'s own 70px band, top row first (t_static, t_tick, t_bound,
# t_progress) - see the fixture's own `col` order.
ROWS = {"t_static": (0, 70), "t_tick": (70, 140), "t_bound": (140, 210),
       "t_progress": (210, 280)}


def row_differs(a, b, y0, y1):
    for y in range(y0, y1):
        row = y * W * 3
        if a[row:row + W * 3] != b[row:row + W * 3]:
            return True
    return False


def render(exe, tmp, name, lvl, tick):
    state = '{"lvl": %d}' % lvl
    return render_raw(exe, tmp, name, DOC, W, H,
                      ["--state", state, "--tick", str(tick)])


def main():
    exe = render_binary(ROOT, "calculator", f"{W}x{H}")
    with tempfile.TemporaryDirectory() as tmp:
        a = render(exe, tmp, "a", lvl=30, tick=0)      # baseline
        b = render(exe, tmp, "b", lvl=30, tick=1500)    # tick moved, lvl did not
        c = render(exe, tmp, "c", lvl=70, tick=0)       # lvl moved, tick did not

        checks = [
            ("t_static: unaffected by tick alone",
            not row_differs(a, b, *ROWS["t_static"])),
            ("t_static: unaffected by a state patch alone",
            not row_differs(a, c, *ROWS["t_static"])),
            ("t_tick: tick alone moves it, with no state patch",
            row_differs(a, b, *ROWS["t_tick"])),
            ("t_tick: a state patch alone does not move it (references no binding)",
            not row_differs(a, c, *ROWS["t_tick"])),
            ("t_bound: tick alone does not move it (references no tick)",
            not row_differs(a, b, *ROWS["t_bound"])),
            ("t_bound: a state patch alone moves it, with tick held still",
            row_differs(a, c, *ROWS["t_bound"])),
            ("t_progress: tick alone moves it, with no state patch "
            "(UI-44 - no literal 'tick' token in its source)",
            row_differs(a, b, *ROWS["t_progress"])),
            ("t_progress: a state patch alone does not move it (references no binding)",
            not row_differs(a, c, *ROWS["t_progress"])),
        ]

    failed = [name for name, ok in checks if not ok]
    for name, ok in checks:
        print(("ok  " if ok else "FAIL") + " " + name)
    if failed:
        print(f"\n{len(failed)}/{len(checks)} failed")
        return 1
    print(f"\nline points expr: {len(checks)}/{len(checks)} ok - all four "
         f"triggers behave as classified (UI-43 + UI-44's progress)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
