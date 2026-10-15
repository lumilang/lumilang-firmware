#!/usr/bin/env python3
"""Complexity, held where it is and driven down deliberately.

    python3 tools/complexcheck.py check       against the committed baseline
    python3 tools/complexcheck.py top [N]     the worst offenders, ranked
    python3 tools/complexcheck.py record      rewrite the baseline (a diff)

WHAT THIS IS FOR. `lumilang/engine/lumilang.c` is 4,676 lines and two agents cannot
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
  * JAVASCRIPT holding a regex literal. lizard 1.24.0's JS reader has no
    regex-literal state: it reads the two slashes as divisions, loses brace
    tracking there, and runs the enclosing function to end of file.
    `docs/src/examples.js` reported a 7-line function as 71 and is skipped
    below; `tools/pageharness.js` is baselined on the same mis-parse (a
    641-line `set innerHTML` that does not exist). A JS number here is only
    as good as that file having no regex literal in it.
  * FILE LENGTH. Deliberately. A 4,676-line file is a real problem and it is
    not one a per-function gate should pretend to police; splitting lumilang.c is
    a decision with owners, not a threshold breach.

@req CI-8
"""

import argparse
import hashlib
import json
import os
import subprocess
import tempfile
import sys
from concurrent.futures import ProcessPoolExecutor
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
    "lumilang/engine/theme/",     # lv_font_conv output; the `Opts:` line says so
    "plugin/host/render/hidpi/fonts/",  # the same faces at 2x (hidpi/mkfonts.py)
    "lumilang/engine/generated/", # tools/lumilanggen.py output, from lumilang.schema.json
    "panel/main/images/",    # LVGL's scripts/LVGLImage.py output (UI-60)
)

# Not "we choose not to measure it" but "lizard measures it wrongly" - see
# JAVASCRIPT above. Kept out of SKIP so that list stays the verbatim copy
# commentcheck.py's own SKIP says it is.
UNPARSEABLE = (
    "/docs/src/examples.js",
)


def _analyse(relative):
    import lizard
    return [(function.name, function.cyclomatic_complexity, function.length) for function in lizard.analyze_file(str(ROOT / relative)).function_list]


def measure():
    """Every function lizard can read, as {key: (complexity, length)}."""
    try:
        import lizard
    except ImportError:
        sys.exit("complexcheck: lizard is not installed (pip install "
                 "-r .github/ci-requirements.txt). Refusing rather than "
                 "reporting a pass it did not measure.")
    files = subprocess.run(["git", "-C", str(ROOT), "ls-files"],
                           capture_output=True, text=True, check=True).stdout.split()
    want = [f for f in files
            # `.inc` is C: #215 split lumilang/engine/lumilang.c into ten .inc parts
            # that lumilang.c #includes, and without this the six worst functions
            # in the renderer - build() at CCN 133 among them - are measured by
            # nothing. lizard reads a .inc as C already; only this list was
            # stopping it.
            if f.endswith((".c", ".h", ".inc", ".py", ".js", ".java"))
            and not any(s in "/" + f for s in SKIP + UNPARSEABLE)]
    out = {}
    cache, path = load_cache(lizard)
    fresh, found = {}, []
    for relative in want:
        source = ROOT / relative
        if not source.exists():
            continue
        digest = hashlib.sha256(source.suffix.encode() + b"\0" + source.read_bytes()).hexdigest()
        found.append((relative, digest))
    todo = sorted({relative for relative, digest in found if digest not in cache})
    analysed = {}
    if todo:  # a cold cache is lizard's pure-Python pass over the whole tree, spread over processes @req PLAB-37
        with ProcessPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
            analysed = dict(zip(todo, pool.map(_analyse, todo, chunksize=16)))
    for relative, digest in found:
        functions = analysed[relative] if digest not in cache else cache[digest]
        fresh[digest] = functions
        for name, complexity, length in functions:
            # Keyed by name, not by line, so that moving a function down a
            # file is not a regression. Same-named functions collapse into one
            # key, worst of each dimension separately: `over_gate` ORs the two,
            # so comparing tuples lets a long low-CCN function hide behind a
            # short high-CCN one.
            key = "%s::%s" % (relative, name)
            was = out.get(key, (0, 0))
            out[key] = (max(complexity, was[0]), max(length, was[1]))
    save_cache(path, fresh)
    return out


def load_cache(lizard):
    """({sha256 of suffix and bytes: [(function, ccn, length)]}, its file). lizard's answer for a
    file is a function of its bytes, its reader (the suffix) and lizard's version, which names the file."""
    base = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache")
    path = base / ("complexcheck-lizard-%s.json" % getattr(lizard, "version", "unknown"))
    try:
        return {k: [tuple(f) for f in v] for k, v in json.loads(path.read_text()).items()}, path
    except (OSError, ValueError):
        return {}, path


def save_cache(path, fresh):
    """This tree's files only, so the cache never outgrows one checkout. Best effort."""
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=path.parent)
        with os.fdopen(fd, "w") as f:
            json.dump(fresh, f)
        os.replace(tmp, path)
    except OSError:
        pass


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
