#!/usr/bin/env python3
"""@req UI-43 @req UI-47 - a `line` whose points mix a `progress` run with
a `repeat.binding` name keeps reading the binding on every frame.

    python3 plugin/host/render/test_line_binding_tick.py

`lumilang/fixtures/line_binding_tick.lumi.json`: one `repeat` instance whose
`line` has point 0 at x = `lvl` (a binding name, `$: lvls`) and point 1 on
a `progress` run. The `progress` run gives the line its per-frame tick
trigger, which recomputes EVERY dynamic run on the line - point 0
included. Until that re-evaluation resolved names through the line's own
repeat identity, a binding name found nothing there and point 0 fell to
x = 0 on the first frame, whatever `lvls` held: two states, one picture.
"""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, render_binary, render_raw  # noqa: E402

DOC = ROOT / "lumilang" / "fixtures" / "line_binding_tick.lumi.json"
W, H = 240, 100


def render(exe, tmp, name, lvl, tick):
    return render_raw(exe, tmp, name, DOC, W, H,
                      ["--state", '{"lvls": [%d]}' % lvl, "--tick", str(tick)])


def main():
    exe = render_binary(ROOT, "calculator", f"{W}x{H}")
    with tempfile.TemporaryDirectory() as tmp:
        seed = render(exe, tmp, "seed", lvl=80, tick=0)
        lo = render(exe, tmp, "lo", lvl=20, tick=1500)
        hi = render(exe, tmp, "hi", lvl=80, tick=1500)
    checks = [
        ("the progress run moved between tick 0 and 1500 (the tick trigger ran)",
         seed != hi),
        ("after the tick trigger ran, two binding values still draw two pictures",
         lo != hi),
    ]
    for name, ok in checks:
        print(("ok  " if ok else "FAIL") + " " + name)
    failed = sum(not ok for _, ok in checks)
    print(f"\nline binding + tick: {len(checks) - failed}/{len(checks)} ok")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
