#!/usr/bin/env python3
"""--density 2 is the same layout with twice the pixels.

    python3 plugin/host/render/test_density.py [--baseline EXE] [--inlined DIR]

Each document below is rendered on wasmsim.SHIPPED's five panels by the tier-2
binary (d=1, built as main builds it) and its -2x twin at --density 2, and every
widget's box at 2 must be twice its box at 1.

EXACT: the px-only layout fixtures (fixed lengths, start-aligned) - exactly 2x,
so a length the density missed is caught at 1 px.
EXAMPLES: lumilang/examples/representative.json's documents, or every one with --all (CI-12). Rounding a `%`, a centring, a flex
share or an `at` at twice the resolution lands a device pixel away, once per
level it nests - finer than 2x the 1x rounding, not wrong - so a coordinate
may be off by 3 px plus 1% of itself (a space-between row floors each gap).
--baseline (main's binary): both builds at d=1 print and draw exactly what it does.
FIGURES: a heap, pool, cost or timing line stands for a panel only at d=1, so d=2
prints none of them and d=1 all, and the 1x build refuses --density
(tools/websim/test_density.js: the same of the wasm modules and the meter). @req WEB-20
GROUP_SIZE: a shapes group's `w` and `h`, and a point expression's `w`, `h` and `px`, read document px, so a shape
sized from them covers 4x the pixels at d=2. @req UI-31 @req UI-43
"""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from render_test_util import ROOT, render_binary  # noqa: E402

PANELS = (("320x240", 167, "rect"), ("480x320", 165, "rect"), ("800x480", 133, "rect"),
          ("240x240", 188, "round"), ("466x466", 461, "round"))
EXACT = ["lumilang/fixtures/" + n + ".lumi.json" for n in (
    "layout_align_col", "layout_align_row", "layout_classes", "layout_justify_col", "layout_justify_row",
    "layout_mm", "layout_wrap", "overflow", "components_keys", "h_expr", "line_points_expr")]


def inline(doc, tmp, given):
    """A document with `use`, as lumilang/examples/render.sh draws it (FMT-5):
    from --inlined when a lab has no lumilanglib, else resolved here."""
    if '"use"' not in doc.read_text():
        return doc
    if given:
        return given / doc.name
    bins = ROOT / "node_modules" / ".bin"
    lib = subprocess.run(["node", str(bins / "lumilanglib"), "resolve", str(doc), "--lib", str(ROOT / "lumilang" / "lib")],
                         capture_output=True, text=True, check=True).stdout
    out = subprocess.run(["node", str(bins / "lumilang-format"), "--stdin", "json"], input=lib,
                         capture_output=True, text=True, check=True).stdout
    path = Path(tmp) / doc.name
    path.write_text(out)
    return path


def run(exe, doc, state, panel, extra=()):
    size, dpi, shape = panel
    cmd = [str(exe), "--size", size, "--dpi", str(dpi), "--shape", shape, "--doc", str(doc)] + list(extra)
    if state:
        cmd += ["--state", state.read_text()]
    return subprocess.run(cmd, capture_output=True, text=True)


def same_as(base, exe, doc, state, panel, tmp):
    """`exe` at d=1 prints and draws what `base` does: all of stdout, and the pixels."""
    outs = []
    for i, e in enumerate((base, exe)):
        extra = []
        prefix = Path(tmp) / f"b{i}"
        r = run(e, doc, state, panel, extra + ["--raw", str(prefix)])
        raw = Path(f"{prefix}-{panel[0]}.rgb")
        outs.append((r.stdout.replace(str(prefix), "PREFIX"), raw.read_bytes() if raw.exists() else None))
    return outs[0] == outs[1] and outs[0][1] is not None


def boxes(exe, doc, state, panel, d):
    r = run(exe, doc, state, panel, ["--density", "2"] if d == 2 else [])
    if r.returncode != 0:
        sys.exit(f"{doc.name} {panel[0]} d={d}: exit {r.returncode}\n{r.stderr[-2000:]}")
    out = [(n["name"] or n["type"], n["x"], n["y"], n["w"], n["h"])
           for n in (json.loads(ln[4:]) for ln in r.stdout.splitlines() if ln.startswith("@@W "))]
    if not out:
        sys.exit(f"{doc.name} {panel[0]} d={d}: no @@W lines - the renderer drew no tree")
    return out


class Tally:
    def __init__(self, label, slack, pct):
        self.label, self.slack, self.pct = label, slack, pct
        self.total = self.exact = self.size_worst = 0
        self.worst, self.fails, self.per = (0, ""), [], {}

    def pair(self, name, panel, p, q):
        offs = [abs(2 * p[k] - q[k]) for k in range(1, 5)]
        off = max(offs)
        self.total += 1
        self.exact += off == 0
        self.size_worst = max(self.size_worst, offs[2], offs[3])
        row = self.per.setdefault(name, [0, 0, 0])
        row[0] += 1
        row[1] += off == 0
        row[2] = max(row[2], off)
        where = f"{name} {panel[0]} '{p[0]}' d1={p[1:]} d2={q[1:]}"
        if off > self.worst[0]:
            self.worst = (off, where)
        if any(o > self.slack + self.pct * abs(2 * p[k + 1]) // 100 for k, o in enumerate(offs)):
            self.fails.append(f"{where}: {off} px off 2x")

    def report(self, show):
        for name, (n, ok, off) in sorted(self.per.items(), key=lambda kv: -kv[1][2]):
            print(f"  {name:28} {ok:5}/{n:<5} exact, worst {off} px")
        print(f"{self.label}: {len(self.per)} documents x {len(PANELS)} panels, {self.exact}/{self.total} boxes "
              f"exactly 2x ({100.0 * self.exact / max(self.total, 1):.2f}%), worst {self.worst[0]} px "
              f"({self.worst[1]}), worst size {self.size_worst} px")
        for f in self.fails[:show]:
            print("FAIL", f)
        if len(self.fails) > show:
            print(f"... and {len(self.fails) - show} more")
        return not self.fails


FIGURES = ("@@MEM ", "@@EXPRS ", "@@EXPRREF ", "@@REDRAW ", '"host_us"')


def figures(exe, twice):
    """The -2x build's figure lines at d=1 and d=2, and the 1x build's refusal; failures as strings."""
    ex = ROOT / "lumilang" / "examples" / "espresso"
    theme = json.dumps({"seed": "#03a9f4", "mode": "dark"})
    bad = []
    args = ["--no-tree", "--redraw", "--expr-ref", "x", "--theme-msg", theme]
    for d in (1, 2):
        r = run(twice, ex / "espresso.lumi.json", ex / "espresso.state.json", PANELS[0],
                args + (["--density", "2"] if d == 2 else []))
        seen = [f for f in FIGURES if f in r.stdout]
        if r.returncode or (d == 1 and len(seen) != len(FIGURES)) or (d == 2 and seen):
            bad.append(f"FIGURES d={d}: exit {r.returncode}, printed {seen}")
    r = run(exe, ex / "espresso.lumi.json", None, PANELS[0], ["--density", "2"])
    if r.returncode != 2 or "@@FRAME" in r.stdout:
        bad.append(f"FIGURES: the 1x build did not refuse --density 2 (exit {r.returncode})")
    return bad


def group_document(shape):
    """A 200x100 shapes group, `across` and `down` half its `w` and `h`, holding `shape` painted red."""
    return {"lumilang": 1, "id": "group_size", "classes": {"red": {"background-color": "#ff0000", "fill-color": "#ff0000"}},
            "root": {"type": "box", "width": "fill", "height": "fill", "children": [
                {"type": "shapes", "width": 200, "height": 100, "binding": {"across": "{w/2}", "down": "{h/2}"},
                 "children": [dict(shape, **{"class": "red"})]}]}}


# A 100x50 document px red area each, read from a group's w and h, a polygon's own w, and `Npx` in its points.
GROUP_SIZE_CASES = {
    "binding": group_document({"type": "box", "at": [50, 50], "width": "{across}", "height": "{down}"}),
    "point w": group_document({"type": "polygon", "points": [[0, 0], ["{100*100/w}", 0], ["{100*100/w}", "{50*100/h}"], [0, "{50*100/h}"]]}),
    "point px": group_document({"type": "polygon", "points": [[0, 0], ["{100px}", 0], ["{100px}", "{50px}"], [0, "{50px}"]]}),
}


def red_pixels(twice, document, density, scratch):
    """The red pixels `document` draws at `density`, or None when no frame came."""
    path, prefix = Path(scratch) / "group_size.lumi.json", Path(scratch) / f"group{density}"
    path.write_text(json.dumps(document))
    for old in Path(scratch).glob(f"group{density}-*.rgb"):
        old.unlink()
    result = run(twice, path, None, PANELS[0], ["--no-tree", "--raw", str(prefix)] + (["--density", "2"] if density == 2 else []))
    raw = next(Path(scratch).glob(f"group{density}-*.rgb"), None)
    if result.returncode or raw is None:
        return None
    data = raw.read_bytes()
    return sum(1 for at in range(0, len(data), 3) if data[at] > 200 and data[at + 1] < 60 and data[at + 2] < 60)


def group_size(twice, scratch):
    """GROUP_SIZE's failures: each case's 100x50 red area at d=1, and 4x its pixels at d=2."""
    failures = []
    for name, document in GROUP_SIZE_CASES.items():
        one, two = (red_pixels(twice, document, density, scratch) for density in (1, 2))
        if one != 100 * 50 or two != 4 * 100 * 50:
            failures.append(f"GROUP_SIZE {name}: a 100x50 shape covers {one} px at d=1 and {two} at d=2, not {100 * 50} and {400 * 50}")
    return failures


def check(t, exe, twice, docs, a, tmp):
    for doc in docs:
        if a.only and a.only not in doc.name:
            continue
        name = doc.name.removesuffix(".lumi.json")
        state = doc.with_name(f"{name}.state.json")
        state = state if state.exists() else None
        src = inline(doc, tmp, a.inlined)
        for panel in PANELS:
            for e in (exe, twice) if a.baseline else ():
                if not same_as(a.baseline, e, src, state, panel, tmp):
                    t.fails.append(f"{name} {panel[0]}: {e.parent.name} at d=1 differs from --baseline")
            one, two = boxes(exe, src, state, panel, 1), boxes(twice, src, state, panel, 2)
            if len(one) != len(two):
                t.fails.append(f"{name} {panel[0]}: {len(one)} widgets at d=1, {len(two)} at d=2")
                continue
            for p, q in zip(one, two):
                t.pair(name, panel, p, q)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--inlined", type=Path, help="the `use` documents, already resolved by lumilanglib")
    ap.add_argument("--only", help="documents whose file name contains this")
    ap.add_argument("--examples", help="space-separated example names (default: representative.json)")
    ap.add_argument("--all", action="store_true", help="every lumilang/examples document, not the representative ones")
    ap.add_argument("--show", type=int, default=40, help="failures printed")
    ap.add_argument("--baseline", type=Path, help="a tier-2 render built without density: d=1 must match it")
    a = ap.parse_args()
    exe = render_binary(ROOT, "clock-faces", "320x240")
    twice = render_binary(ROOT, "clock-faces", "320x240", twice=True)
    exact, examples = Tally("EXACT", 0, 0), Tally("EXAMPLES", 3, 1)
    with tempfile.TemporaryDirectory() as tmp:
        check(exact, exe, twice, [ROOT / p for p in EXACT], a, tmp)
        ex_dir = ROOT / "lumilang" / "examples"
        keep = None if a.all else set(a.examples.split() if a.examples else json.loads((ex_dir / "representative.json").read_text())["examples"])
        check(examples, exe, twice, sorted(p for p in ex_dir.glob("*/*.lumi.json") if keep is None or p.parent.name in keep), a, tmp)
        failures = figures(exe, twice) + group_size(twice, tmp)
    ok = exact.report(a.show)
    ok = examples.report(a.show) and ok
    print("FIGURES: d=1 prints every heap/pool/cost/timing line, d=2 none; GROUP_SIZE: w and h are document px" if not failures else "\n".join(failures))
    return 0 if ok and not failures else 1


if __name__ == "__main__":
    sys.exit(main())
