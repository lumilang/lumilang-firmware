#!/usr/bin/env python3
"""Build and run test_lumilang_templates.c: UI-58's components rendered from
their definitions through each instance's scope (LUMILANG_TEMPLATES), LVGL faked.

    python3 panel/test/test_lumilang_templates.py          build and run everything
    python3 panel/test/test_lumilang_templates.py --help   this text

Each listed `lumilang/fixtures/components_*.lumi.json` is rendered from its
template and its `.expanded.json` written out, at a state and then patched to
another: the C side holds the two to the same widgets, bound properties
recorded, state keys read (in order) and patch-or-rebuild. Then both draw the
same pixels at 800x480 and 320x240 through lumilang/render_harness
(`build.py --templates` and the plain build). Last, the boundary: a read of
`$`, `set`, `emit`, `id` or `expr` outside lumilang_scope.inc is counted per
file and may not grow past BOUNDARY, so a new read site is seen and routed
through the scope. Exits non-zero on any difference.

@req UI-58
"""
import json
import re
import subprocess
import sys
from pathlib import Path
from tempfile import mkdtemp

from lumilang_cc import ROOT, run

FIXTURES = ROOT / "lumilang" / "fixtures"
RENDER = ROOT / "lumilang" / "render_harness" / "build"
# The fixtures read wholly through the scope so far, each with two states, every
# scoped key distinct and the unscoped twins wrong; the second patches the first.
CASES = {
    "components_keys": (
        {"g": 4, "a.v": 3, "a.name": "alpha", "a.p.w": 5, "a.d.v": 2, "a.lvl": 10, "a.t.w": 5,
         "b.v": 8, "b.name": "beta", "b.p.w": 9, "b.d.v": 7, "b.lvl": 80, "b.t.w": 9,
         "r_0.v": 5, "r_0.name": "r0", "r_0.p.w": 3, "r_0.d.v": 6, "r_0.lvl": 50,
         "r_1.v": 1, "r_1.name": "r1", "r_1.p.w": 12, "r_1.d.v": 4, "r_1.lvl": 0,
         "q_0.v": 2, "q_1.v": 9, "v": 50, "name": "WRONG", "w": 40, "lvl": 60},
        {"g": 4, "a.v": 3, "a.name": "ALPHA", "a.p.w": 5, "a.d.v": 3, "a.lvl": 90, "a.t.w": 11,
         "b.v": 8, "b.name": "beta", "b.p.w": 9, "b.d.v": 9, "b.lvl": 20, "b.t.w": 9,
         "r_0.v": 5, "r_0.name": "r0", "r_0.p.w": 7, "r_0.d.v": 6, "r_0.lvl": 50,
         "r_1.v": 1, "r_1.name": "r1", "r_1.p.w": 12, "r_1.d.v": 1, "r_1.lvl": 100,
         "q_0.v": 2, "q_1.v": 9, "v": 50, "name": "WRONG", "w": 40, "lvl": 60}),
    "components_names": (
        {"a.n": 1, "a.v": 3, "a.items": [{"name": "a0"}, {"name": "a1"}], "r_0.n": 4, "r_0.v": 7,
         "r_0.items": [{"name": "p"}], "r_1.n": 0, "r_1.v": 1, "r_1.items": [], "n": 9, "v": 5,
         "items": [{"name": "WRONG"}]},
        {"a.n": 2, "a.v": 6, "a.items": [{"name": "a0"}, {"name": "a1"}], "r_0.n": 4, "r_0.v": 7,
         "r_0.items": [{"name": "p"}], "r_1.n": 5, "r_1.v": 1, "r_1.items": [], "n": 9, "v": 5,
         "items": [{"name": "WRONG"}]}),
}
# Reads of a scoped string outside lumilang_scope.inc, per file: b2 and b3 take these down.
BOUNDARY = {"lumilang_action.inc": 5, "lumilang_build.inc": 3, "lumilang_drag.inc": 3, "lumilang_image.inc": 1,
            "lumilang_internal.h": 3, "lumilang_layer.inc": 1, "lumilang_prop.inc": 4, "lumilang_shapes.inc": 5}
SCOPED_READ = re.compile(r"lumiv_get\([^()]*(?:\([^()]*\))*[^()]*, LUMIK_(?:_|SET|EMIT|ID|EXPR)\)")


def verdict(ok, what, bad):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        bad.append(what)


def pixels(binary, doc, state, size, png, *extra):
    subprocess.run([str(binary), "--doc", str(doc), "--state", str(state), "--size", size, "--out", str(png), *extra],
                   check=True, capture_output=True)
    return png.read_bytes()


def boundary(bad):
    main = ROOT / "panel" / "main"
    over = []
    for f in sorted([*main.glob("lumilang*.inc"), main / "lumilang.c", main / "lumilang_internal.h"]):
        if f.name not in ("lumilang_scope.inc", "lumilang_expand.inc"):
            n = len(SCOPED_READ.findall(f.read_text()))
            if n > BOUNDARY.get(f.name, 0):
                over.append(f"{f.name} {n} > {BOUNDARY.get(f.name, 0)}")
    verdict(not over, "no new read of `$`, `set`, `emit`, `id` or `expr` outside lumilang_scope.inc"
            + (f": {', '.join(over)}" if over else ""), bad)


def main():
    tmp = Path(mkdtemp(prefix="templates-"))
    lines = []
    for name, states in CASES.items():
        paths = [tmp / f"{name}.{i}.json" for i in range(2)]
        for p, st in zip(paths, states):
            p.write_text(json.dumps(st))
        lines.append("|".join(map(str, [FIXTURES / f"{name}.lumi.json", FIXTURES / f"{name}.expanded.json", *paths])))
    (tmp / "cases").write_text("\n".join(lines) + "\n")
    rc = run("test_lumilang_templates", __doc__, {"LUMILANG_CASES": str(tmp / "cases")},
             cflags=("-DLUMILANG_TEMPLATES=1", "-DLUMILANG_READ_TRACE"))
    if {"-h", "--help", "--where"} & set(sys.argv):
        return rc
    bad = []
    tpl, plain = RENDER / "render_harness-templates", RENDER / "render_harness"
    for name in CASES:
        for size in ("800x480", "320x240"):
            same = tpl.exists() and plain.exists() and all(
                pixels(tpl, FIXTURES / f"{name}.lumi.json", tmp / f"{name}.{i}.json", size, tmp / "a.png")
                == pixels(plain, FIXTURES / f"{name}.expanded.json", tmp / f"{name}.{i}.json", size, tmp / "b.png")
                for i in range(2))
            verdict(same, f"{name}: template and written out draw the same pixels at {size}, both states "
                    "(render_harness; `python3 lumilang/render_harness/build.py [--templates]` first)", bad)
        # Mid-ease: the second state at 200 ms, the frame 150 ms into its 300 ms ease: each instance's slot is its own.
        steps = tmp / f"{name}.steps.json"
        steps.write_text(json.dumps(list(CASES[name])))
        mid = ("--step-ms", "100", "--tick", "350")
        verdict(tpl.exists() and pixels(tpl, FIXTURES / f"{name}.lumi.json", steps, "800x480", tmp / "a.png", *mid)
                == pixels(plain, FIXTURES / f"{name}.expanded.json", steps, "800x480", tmp / "b.png", *mid),
                f"{name}: the same frame mid-ease, 150 ms into a state change's ease", bad)
    boundary(bad)
    print(f"templates: {len(CASES)} fixture(s), {len(bad)} failed")
    return int(bool(bad or rc))


if __name__ == "__main__":
    sys.exit(main())
