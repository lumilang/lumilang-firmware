#!/usr/bin/env python3
"""Complexity, held where it is and driven down deliberately.

    python3 tools/complexcheck.py check       against the committed baseline
    python3 tools/complexcheck.py top [N]     the worst offenders, ranked
    python3 tools/complexcheck.py record      rewrite the baseline (a diff)

WHAT THIS IS FOR. `panel/main/lumilang.c` is 4,676 lines and two agents cannot
work in it at once; `k8s/esp32-lab/bin/labctl` is 2,891 lines of which 2,010
are at top level. That is a cost this repository pays in scheduling, every
day, and until now nothing measured it. This does - and then refuses to let it
get worse.

IT IS A RATCHET, NOT A ZERO. Unlike `ruff check`, which is held at zero
because fifty findings were fixable in an afternoon, 214 functions are over a
sane gate today and no honest process gets that to zero soon. So today's
numbers are the baseline, they may only go DOWN, and a function that is not in
the baseline may not cross the gate. Same shape as
`lumilang/test_render_boundary.py`'s EXPECTED_MIGRATE and the lvglcmp suite's
`baseline.json`, and for the same reason: a number that may only improve is a
number people actually improve.

THE METRIC IS LIZARD'S CCN, NOT RUFF'S C901, and that choice is not cosmetic.
ruff already carries C901 and the PLR09xx family and would cover the Python
half by itself - but it cannot see C at all, and C is where the worst of this
tree is (`probe_discover` at CCN 213 over 1,287 lines; `build()` in lumilang.c at
132 over 573). Worse, the two disagree by two to three times on the same
function - lizard scores `check_run` at 179 where ruff's C901 says 60, because
they count boolean operators differently. Two checks that disagree about the
same function is how a rule gets argued with instead of obeyed. One tool, one
number, one baseline; ruff's complexity rules stay off.

WHAT IS NOT MEASURED, said out loud so nobody reads a green run as complete:

  * SHELL. lizard has no shell reader and neither has anything else credible.
    `labctl` is the second-largest file in the tree and is invisible here. Its
    problem is not function complexity anyway - it is that 2,010 of its 2,891
    lines are at top level, which is a shape no complexity tool reports.
  * COGNITIVE complexity. lizard measures cyclomatic only. clang-tidy's
    `readability-function-cognitive-complexity` would add it for C alone, at
    the cost of the whole compile-database rewrite documented in
    ~/research/reports/quality-scanner.md. Not worth a second toolchain yet.
  * NESTING DEPTH. lizard ships `-Ens`, and it is wrong: it reports 111 for a
    29-line function because it counts nested structures cumulatively per
    file, not maximum depth per function. Measured, discarded, recorded here
    so the next person does not spend the afternoon finding out again.
  * FILE LENGTH. Deliberately. A 4,676-line file is a real problem and it is
    not one a per-function gate should pretend to police; splitting lumilang.c is
    a decision with owners, not a threshold breach.

@req CI-8
"""

import argparse
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools" / "complexity-baseline.json"

# The gate a function that is NOT already in the baseline may not cross.
# 15 is the conventional edge of "high" for McCabe; 100 lines is where a
# function stops fitting on a screen by any reading. A function over either is
# not thereby wrong - it is thereby something a reviewer should have been
# asked about.
GATE_CCN = 15
GATE_LEN = 100

# Vendored, generated, or not ours. Each entry needs a reason.
SKIP = (
    "managed_components/",   # LVGL, cJSON, mqtt, the touch drivers - upstream
    "/build/",               # build trees
    "node_modules/",
    "panel/main/theme/",     # lv_font_conv output; the `Opts:` line says so
    "panel/main/jsmn/",      # vendored single-header parser, arrived with #203
    "panel/main/generated/", # tools/lumilanggen.py output, from lumilang.schema.json
    "plugin/plugins/json-stream/third_party/jsonsl/",  # vendored jsonsl
                              # (MIT, unmaintained since 2017); same
                              # reasoning as panel/main/jsmn/ above - two
                              # real bugs were found and fixed in the
                              # vendored copy (see jsonsl.c's own comments
                              # next to jsonsl_jpr_match_state()), but its
                              # complexity is upstream's shape, not this
                              # tree's to hold to GATE_CCN/GATE_LEN.
    "plugin/plugins/calculator-wasm/third_party/printf/",  # vendored
                              # mpaland/printf (MIT, #565/#588); same
                              # reasoning as jsonsl above - a printf engine's
                              # format-specifier dispatch (_vsnprintf,
                              # _ntoa_format, _ftoa, _etoa) is inherently one
                              # big switch over every conversion this project
                              # never patches, so its CCN is upstream's shape
                              # to carry, not this tree's to hold down or
                              # baseline as if it were ours to pay off.
)


def measure():
    """Every function lizard can read, as {key: (ccn, length)}."""
    try:
        import lizard
    except ImportError:
        sys.exit("complexcheck: lizard is not installed (pip install "
                 "-r .github/ci-requirements.txt). Refusing rather than "
                 "reporting a pass it did not measure.")
    files = subprocess.run(["git", "-C", str(ROOT), "ls-files"],
                           capture_output=True, text=True, check=True).stdout.split()
    want = [f for f in files
            # `.inc` is C: #215 split panel/main/lumilang.c into ten .inc parts
            # that lumilang.c #includes, and without this the six worst functions
            # in the renderer - build() at CCN 133 among them - are measured by
            # nothing. lizard reads a .inc as C already; only this list was
            # stopping it.
            if f.endswith((".c", ".h", ".inc", ".py", ".js", ".java"))
            and not any(s in "/" + f for s in SKIP)]
    out = {}
    for rel in want:
        p = ROOT / rel
        if not p.exists():
            continue
        for fn in lizard.analyze_file(str(p)).function_list:
            # Keyed by name, not by line, so that moving a function down a
            # file is not a regression. A file with two same-named statics
            # keeps both under one key and the worse one wins, which is the
            # safe direction.
            key = "%s::%s" % (rel, fn.name)
            ccn, length = fn.cyclomatic_complexity, fn.length
            was = out.get(key)
            if was is None or (ccn, length) > was:
                out[key] = (ccn, length)
    return out


def over_gate(ccn, length):
    return ccn > GATE_CCN or length > GATE_LEN


def load_baseline():
    if not BASELINE.exists():
        sys.exit("complexcheck: no baseline at %s. `record` writes one."
                 % BASELINE.relative_to(ROOT))
    d = json.loads(BASELINE.read_text())
    return {k: tuple(v) for k, v in d["functions"].items()}


def compare(now, base):
    """(worse, entered, gone, better) - four lists of one-line strings."""
    worse, entered, gone, better = [], [], [], []
    for key, (ccn, length) in sorted(now.items()):
        if key not in base:
            if over_gate(ccn, length):
                entered.append("%s: CCN %d, length %d" % (key, ccn, length))
            continue
        bc, bl = base[key]
        moved = "%s: CCN %d -> %d, length %d -> %d" % (key, bc, ccn, bl, length)
        if ccn > bc or length > bl:
            worse.append(moved)
        elif ccn < bc or length < bl:
            better.append(moved)
    for key in sorted(set(base) - set(now)):
        gone.append("%s: was CCN %d, length %d" % (key, *base[key]))
    return worse, entered, gone, better


def explain(worse, entered, gone):
    """Why each kind of failure is a failure. One paragraph each, at most."""
    if worse:
        yield ("A baselined function got worse. The numbers in %s may only go "
               "down." % BASELINE.relative_to(ROOT))
    if entered:
        yield ("A function crossed CCN %d or %d lines. Split it, or say in the "
               "PR why it has to be this way and `record` it."
               % (GATE_CCN, GATE_LEN))
    if gone:
        yield ("A baselined function is no longer measured. Deleting or "
               "splitting one is good news - but so is a rename, and a rename "
               "is how a regression hides. `record` it, so the diff says which "
               "happened.")


def cmd_check(_a):
    now, base = measure(), load_baseline()
    worse, entered, gone, better = compare(now, base)

    for label, rows in (("WORSE", worse), ("NEW OVER THE GATE", entered),
                        ("NO LONGER MEASURED", gone)):
        if rows:
            print("%s:" % label)
            for r in rows:
                print("  %s" % r)
    if better:
        print("improved (%d) - run `record` to bank them:" % len(better))
        for r in better[:10]:
            print("  %s" % r)

    if not (worse or entered or gone):
        print("ok - %d functions measured, %d baselined, none worse, none new "
              "over CCN %d / %d lines"
              % (len(now), len(base), GATE_CCN, GATE_LEN))
        return 0
    print()
    for line in explain(worse, entered, gone):
        print(line)
    return 1


def cmd_top(a):
    now = measure()
    rows = sorted(now.items(), key=lambda kv: (-kv[1][0], -kv[1][1]))
    print("%4s %6s  %s" % ("CCN", "lines", "function"))
    for key, (ccn, length) in rows[:a.n]:
        print("%4d %6d  %s" % (ccn, length, key))
    print()
    for t in (10, 15, 25, 40, 60):
        print("  CCN > %-3d %4d functions" % (t, sum(1 for v in now.values() if v[0] > t)))
    return 0


def cmd_record(_a):
    now = measure()
    keep = {k: list(v) for k, v in sorted(now.items()) if over_gate(*v)}
    BASELINE.write_text(json.dumps({
        "why": "Today's complexity, so that tomorrow's may not be worse. "
               "See tools/complexcheck.py. These numbers may only go down.",
        "gate": {"ccn": GATE_CCN, "length": GATE_LEN},
        "measured": len(now),
        "functions": keep,
    }, indent=1, sort_keys=True) + "\n")
    print("wrote %s: %d of %d functions are over the gate"
          % (BASELINE.relative_to(ROOT), len(keep), len(now)))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("check").set_defaults(fn=cmd_check)
    t = sub.add_parser("top")
    t.add_argument("n", nargs="?", type=int, default=20)
    t.set_defaults(fn=cmd_top)
    sub.add_parser("record").set_defaults(fn=cmd_record)
    a = ap.parse_args(argv)
    if not getattr(a, "fn", None):
        a.fn = cmd_check
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
