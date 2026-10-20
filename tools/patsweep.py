#!/usr/bin/env python3
"""patsweep - how each renderer function's cost grows with one document size, by callgrind on host.

    patsweep.py PATTERN [--event build|patch|frame|drag] [--sizes 16,32,...] [--drop K] [--top N]
                        [--memo] [--probe IR] [--tree DIR] [--json OUT]

The empirical half of `@cost` (tools/loopscan.py). One patbench pattern (tools/patbench.py list) is
generated at 5-7 sizes, doubling, and one event is run under callgrind, collecting only inside its
symbol (build ph_build, patch ph_patch, frame ph_steady, drag drag_frame, step ph_patch and ph_settle). Per function: inclusive
Ir and call count at each size, and the log-log slope of each against n over the sizes left after
dropping the K smallest (fixed overhead). Slope ~1 is linear, ~2 quadratic.

Reported, super-linear first (slope >= --min-slope), ranked by slope x Ir at the largest size, then
the five dearest below it: the slope, Ir, its share, calls and their slope,
the function's declared `@cost` degree, and FINDING where the slope it declares is above that
degree + 0.5 (a slope in one variable cannot honestly exceed the total degree): the event's slope
for a cost declared per this event, else the slope per call (Ir slope - calls slope). Hidden nesting: a call edge whose
count grows >= 0.6 faster than its caller's calls - the callee runs O(n) times per call.
`--memo`: memoisation candidates ranked by inclusive Ir x calls, with Ir per call and the hit rate
a memo must beat to pay (probe / Ir per call, `--probe` Ir a lookup, default 30). A candidate is
then traced per argument as #1713 did (.claude/skills/complexity-audit/SKILL.md).

Validated on #1649: at 3c989126e^ the expression pool's intern walked a list (slope ~2); at main ~1.
Labs only: CI runners have no valgrind. Needs tools/wasmsim/build/native/render (metercal.build_native);
a drag, a harness tier-2 render (host_render's bench flags).

@req MEA-7
"""
import argparse
import json
import math
import os
import re
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import loopscan  # noqa: E402
import patbench as pb  # noqa: E402

EVENTS = {"build": "ph_build", "patch": "ph_patch", "frame": "ph_steady", "drag": "drag_frame",
          "step": "ph_patch,ph_settle"}   # step: a patch and the frames after it (a 3D drag step's repaint)
SAME = {"build": {"build", "document"}, "patch": {"patch"}, "frame": {"frame", "draw"}, "drag": {"drag", "frame"},
        "step": {"patch", "update", "frame", "draw", "drag"}}
DRAG = "120,160,360,160,8"
FRAMES = 4


def default_sizes(pattern):
    sizes = pb.PATTERNS[pattern][1]
    lo, hi = max(1, min(sizes) // 4), max(sizes)
    out, n = [], lo
    while n <= hi:
        out.append(n)
        n *= 2
    return out


def native(tree, event, exe=None):
    """The renderer to run: --exe, else the wasmsim native build; a drag needs host_render's bench flags, which
    that build compiles out (__WASMSIM__), so it takes a harness tier-2 build."""
    if exe:
        return Path(exe)
    if event in ("drag", "step"):
        t2 = sorted((Path(tree) / "plugin" / "host" / "build" / "t2").glob("*/render"))
        if not t2:
            sys.exit("patsweep: a drag sweep needs a tier-2 render: `python3 plugin/host/harness.py render "
                     "clock-faces --size 480x320 --no-tree`, or name one with --exe")
        return t2[0]
    exe = Path(tree) / "tools" / "wasmsim" / "build" / "native" / "render"
    if not exe.exists():
        sys.exit(f"patsweep: no {exe}, so nothing can be swept. Build it there with tools/wasmsim/metercal.py.")
    return exe


def argv_for(event, doc, st, touch, size=None, extra=()):
    a = [*extra, "--size", size or pb.SIZE, "--dpi", "150", "--partial", "--no-tree", "--doc", str(doc), "--state", json.dumps(st)]
    if event == "drag":
        return a + ["--board-loop", "--redraw", "--drag-xy", DRAG]
    return a + ["--again-state", json.dumps(touch), "--phases", str(FRAMES)]


def was_refused(text):
    """Whether the render's output says it refused the document; the `"refused":N` counters of @@PHASES do not."""
    return re.search(r"\brefus(?!ed\":)", text) is not None


def callgrind(exe, event, argv, tmp):
    out = Path(tmp) / "cg.out"
    out.unlink(missing_ok=True)
    r = subprocess.run(["valgrind", "--tool=callgrind", *(f"--toggle-collect={symbol}*" for symbol in EVENTS[event].split(",")),
                        f"--callgrind-out-file={out}", str(exe), *argv],
                       capture_output=True, text=True, env={**os.environ, "LUMILANG_THEME": "hearth-dark"})
    if was_refused(r.stdout + r.stderr):
        return None
    if r.returncode or not out.exists():
        sys.exit(f"patsweep: the render failed ({r.returncode}): {(r.stdout + r.stderr)[-600:]}")
    return parse(out.read_text())


def parse(text):
    """callgrind's out file -> ({fn: inclusive Ir}, {fn: calls}, {(caller, callee): calls})."""
    names, self_ir, call_ir = {}, defaultdict(int), defaultdict(int)
    calls, edges = defaultdict(int), defaultdict(int)
    fn = cfn = None
    pending = None
    for ln in text.splitlines():
        if ln.startswith(("fn=", "cfn=")):
            key, rest = ln.split("=", 1)
            m = re.match(r"\((\d+)\)(?: (.*))?", rest)
            name = (names.setdefault(m.group(1), m.group(2)) if m.group(2) else names[m.group(1)]) if m else rest
            if key == "fn":
                fn = name
            else:
                cfn = name
        elif ln.startswith("calls="):
            pending = int(ln.split("=", 1)[1].split()[0])
        elif ln and (ln[0].isdigit() or ln[0] in "+-*") and fn:
            parts = ln.split()
            ir = int(parts[-1]) if len(parts) > 1 else 0
            if pending is not None:
                call_ir[fn] += ir
                calls[cfn] += pending
                edges[(fn, cfn)] += pending
                pending = None
            else:
                self_ir[fn] += ir
    incl = {f: self_ir[f] + call_ir[f] for f in set(self_ir) | set(call_ir)}
    return incl, dict(calls), dict(edges)


def short(fn):
    """callgrind's `name'2`, `name.isra.0` and `file:name` reduced to the C name loopscan knows."""
    return re.sub(r"(\.(isra|constprop|part|cold)\.\d+)+$", "", re.sub(r"'\d+$", "", fn.split(":")[-1]))


def fold(incl, calls, edges, event):
    """Merge a function's clones and recursion levels (max Ir, summed calls) and drop what is outside the
    event: its symbol, everything above it (their figures repeat its own) and unnamed addresses."""
    symbols = EVENTS[event].split(",")
    top = sum(max((cost for function, cost in incl.items() if short(function) == symbol), default=0) for symbol in symbols)
    keep = lambda f: not f.startswith("0x") and short(f) not in symbols and incl.get(f, 0) < top  # noqa: E731
    i2, c2, e2 = defaultdict(int), defaultdict(int), defaultdict(int)
    for f, v in incl.items():
        if keep(f):
            i2[short(f)] = max(i2[short(f)], v)
    for f, v in calls.items():
        if keep(f):
            c2[short(f)] += v
    for (a, b), v in through_stubs(edges).items():
        if keep(a) and keep(b) and short(a) != short(b):
            e2[(short(a), short(b))] += v
    return dict(i2), dict(c2), dict(e2), top


def through_stubs(edges):
    """Edges into an unnamed PLT stub moved to the one function it forwards to."""
    via = defaultdict(set)
    for a, b in edges:
        if a.startswith("0x"):
            via[a].add(b)
    out = defaultdict(int)
    for (a, b), v in edges.items():
        out[(a, next(iter(via[b])) if b.startswith("0x") and len(via[b]) == 1 else b)] += v
    return out


def slope(ns, ys):
    pts = [(math.log(n), math.log(y)) for n, y in zip(ns, ys) if y > 0]
    if len(pts) < 3:
        return None
    mx = sum(p[0] for p in pts) / len(pts)
    my = sum(p[1] for p in pts) / len(pts)
    den = sum((p[0] - mx) ** 2 for p in pts)
    return sum((p[0] - mx) * (p[1] - my) for p in pts) / den if den else None


def sweep(pattern, event, sizes, tree=ROOT, log=print, exe=None, size=None, extra=()):
    exe = native(tree, event, exe)
    runs = []
    with tempfile.TemporaryDirectory(prefix="patsweep-") as tmp:
        for n in sizes:
            doc = Path(tmp) / f"{pattern}_{n}.lumi.json"
            d = pb.PATTERNS[pattern][0](n)
            body = {"lumilang": 1, "id": f"sw_{pattern}_{n}", "classes": pb.CLASSES}
            body.update(d if "root" in d else {"root": d}, id=body["id"])
            doc.write_text(json.dumps(body))
            st, touch, _ = pb.states_of(pattern, n)
            got = callgrind(exe, event, argv_for(event, doc, st, touch, size, extra), tmp)
            if got is None:                 # past what the renderer builds: the sweep ends at the size before
                log(f"  {pattern}@{n}: refused by the renderer; the sweep stops here", file=sys.stderr)
                break
            incl, calls, edges, top = fold(*got, event)
            if not top or not incl:
                sys.exit(f"patsweep: {pattern}@{n}: callgrind collected nothing inside {EVENTS[event]}")
            runs.append((n, incl, calls, edges, top))
            log(f"  {pattern}@{n}: {top:,} Ir in {EVENTS[event]}", file=sys.stderr)
    return runs


def analyse(runs, drop, declared, event, always=()):
    used = runs[drop:] if len(runs) - drop >= 3 else runs
    ns = [r[0] for r in used]
    top_ir = runs[-1][4]
    rows = [row(fn, ns, used, runs[-1], top_ir, declared.get(fn, (None, None)), event)
            for fn, ir_max in runs[-1][1].items() if ir_max >= top_ir * 0.005 or fn in always]
    rows.sort(key=lambda r: -(max(r["slope"] or 0, 0) * r["ir"]))
    return rows, hidden_edges(ns, used, runs[-1])


def row(fn, ns, used, last, top_ir, declared, event):
    """One function's slopes against its `@cost`: a cost declared per this event holds the event's slope; one
    per call or per item, the slope per call."""
    s = slope(ns, [r[1].get(fn, 0) for r in used])
    cs = slope(ns, [r[2].get(fn, 0) for r in used])
    deg, per = declared
    held = s if per in SAME[event] or s is None or cs is None else s - cs
    return {"fn": fn, "slope": s, "ir": last[1][fn], "share": last[1][fn] / top_ir, "calls": last[2].get(fn, 0),
            "calls_slope": cs, "declared": deg, "held_slope": held,
            "finding": held is not None and deg is not None and held > deg + 0.5}


def hidden_edges(ns, used, last):
    hidden = []
    for (a, b), c_max in last[3].items():
        es = slope(ns, [r[3].get((a, b), 0) for r in used])
        cs = slope(ns, [r[2].get(a, 0) or 1 for r in used])
        if es is not None and cs is not None and es - cs >= 0.6 and es >= 1.5:
            hidden.append({"caller": a, "callee": b, "edge_slope": es, "caller_calls_slope": cs, "calls": c_max})
    hidden.sort(key=lambda h: -h["calls"])
    return hidden


def memo_rows(runs, probe):
    incl, calls = runs[-1][1], runs[-1][2]
    out = []
    for fn, c in calls.items():
        if c < 2 or fn not in incl or incl[fn] / c < 2 * probe:
            continue                    # a call cheaper than two probes cannot pay below a 50 % hit rate
        per = incl[fn] / c
        out.append({"fn": fn, "calls": c, "ir": incl[fn], "ir_per_call": per, "break_even_hit": probe / per})
    out.sort(key=lambda r: -(r["ir"] * r["calls"]))
    return out


def args(argv):
    ap = argparse.ArgumentParser(prog="patsweep.py", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pattern", choices=sorted(pb.PATTERNS))
    ap.add_argument("--event", choices=sorted(EVENTS), default="build")
    ap.add_argument("--sizes", help="comma-separated n, doubling (default: from the pattern's sizes)")
    ap.add_argument("--drop", type=int, default=1, help="smallest sizes left out of the fit (default 1)")
    ap.add_argument("--top", type=int, default=15)
    ap.add_argument("--min-slope", type=float, default=1.25,
                    help="list functions at or above this slope first, then the five dearest below it")
    ap.add_argument("--fn", help="comma-separated functions always reported, however small")
    ap.add_argument("--memo", action="store_true", help="also rank memoisation candidates")
    ap.add_argument("--probe", type=float, default=30.0, help="Ir one memo lookup costs (default 30)")
    ap.add_argument("--tree", default=str(ROOT), help="measure the native binary built in this checkout")
    ap.add_argument("--exe", help="the render binary (default: the tree's wasmsim native build; a drag, a tier-2 one)")
    ap.add_argument("--json", help="write the analysis here")
    ap.add_argument("--size", help=f"the display, WxH (default {pb.SIZE})")
    ap.add_argument("--render-arg", action="append", default=[], help="passed to the render first, e.g. "
                    "--render-arg=--scene-moving --render-arg=2 (repeatable)")
    a = ap.parse_args(argv)
    a.sizes = [int(s) for s in a.sizes.split(",")] if a.sizes else default_sizes(a.pattern)
    if len(a.sizes) < 4:
        ap.error("at least 4 sizes: a slope from fewer is not a measurement")
    return a


def main(argv=None):
    a = args(argv)
    fns = loopscan.scan(loopscan.default_files())
    declared = {n: (r["declared"], (re.search(r"\bper\s+(\w+)", r["cost"]) or [None, None])[1])
                for n, r in fns.items() if r["declared"] is not None}
    runs = sweep(a.pattern, a.event, a.sizes, a.tree, exe=a.exe, size=a.size, extra=a.render_arg)
    if len(runs) < 4:
        sys.exit(f"patsweep: only {len(runs)} sizes measured; a slope needs 4")
    sizes = [r[0] for r in runs]
    always = set(a.fn.split(",")) if a.fn else set()
    rows, hidden = analyse(runs, a.drop, declared, a.event, always)
    memo = memo_rows(runs, a.probe) if a.memo else []
    report(a, sizes, rows, hidden, memo, always)
    if a.json:
        Path(a.json).write_text(json.dumps({"pattern": a.pattern, "event": a.event, "sizes": sizes, "rows": rows,
                                            "hidden": hidden, "memo": memo}, indent=1))
    return 0


def fmt_row(r):
    s = "-" if r["slope"] is None else f"{r['slope']:.2f}"
    c = "-" if r["calls_slope"] is None else f"{r['calls_slope']:.2f}"
    d = "-" if r["declared"] is None else str(r["declared"])
    return (f"{r['fn'][:34]:34} {s:>6} {r['ir']:>13,} {r['share']:>6.1%} {r['calls']:>9,} {c:>7} {d}"
            + ("  FINDING: slope above the declared degree" if r["finding"] else ""))


def report(a, sizes, rows, hidden, memo, always):
    print(f"{a.pattern} / {a.event} at {a.size or pb.SIZE}, n = {sizes} (fit over n >= {sizes[min(a.drop, len(sizes) - 3)]}) [meas, host x86-64 Ir]")
    print(f"{'function':34} {'slope':>6} {'Ir@nmax':>13} {'share':>6} {'calls':>9} {'c.slope':>7} @cost")
    lin = [r for r in rows if (r["slope"] or 0) < a.min_slope]
    rows = ([r for r in rows if (r["slope"] or 0) >= a.min_slope or r["fn"] in always]
            + [r for r in lin[:5] if r["fn"] not in always])
    for r in rows[:a.top]:
        print(fmt_row(r))
    for h in hidden[:a.top]:
        print(f"hidden nesting: {h['caller']} -> {h['callee']}: calls grow n^{h['edge_slope']:.2f}, "
              f"the caller's n^{h['caller_calls_slope']:.2f} ({h['calls']:,} at n={sizes[-1]})")
    for m in memo[:a.top]:
        print(f"memo? {m['fn'][:34]:34} {m['calls']:>9,} calls {m['ir_per_call']:>9.0f} Ir/call "
              f"pays above a {m['break_even_hit']:.0%} hit rate")


if __name__ == "__main__":
    sys.exit(main())
