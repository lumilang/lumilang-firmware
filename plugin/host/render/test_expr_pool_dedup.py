#!/usr/bin/env python3
"""@req UI-44 - the lumiexpr interning pool (part 2): compiled expressions
shared by exact authored-source match across widgets are compiled ONCE and
refcounted, not once per widget. Proves three things a right-sized-but-
unshared lumiexpr_t (part 1 alone) cannot:

  1. Dedup actually happens: 4 widgets sharing one identical points-expr
     source collapse to ONE pool entry (@@EXPRPOOL), refcount 4
     (@@EXPRPOOLREF) - contrasted with 4 structurally-identical widgets
     using 4 DISTINCT sources, which stay 4 entries. lumilangcheck.js's
     points_expr_node_count() gives the real per-entry byte cost cited in
     this file's own docstring below, not an estimate.
  2. A document swap that frees SOME but not all referencing widgets
     drops the refcount and the entry survives (valgrind-clean).
  3. A swap that frees ALL of them frees the entry - exactly at zero, not
     before (valgrind would catch a use-after-free if the entry died
     early) and not after (valgrind would catch a leak if it never died).
  4. A shapes group's repeat of 20 lines, whose tip reads state, holds the
     one entry with refcount 1 - the repeat's one record reads it for every
     instance - and frees it with the group.

    python3 plugin/host/render/test_expr_pool_dedup.py

Needs valgrind - a lab tool, skips itself, loudly, if it is not on PATH,
the same convention test_pt_expr_lifecycle.py/test_flow_lifecycle.py use.

Real numbers (lumilangcheck's pointsExprNodeCount(), parity-
checked against the real C compiler by panel/test/test_lumilang_expr.c's own
fixture_parity()): the shared y-formula below is 16 instructions, 0 names
-> 128 B per compile (16 * sizeof(lumiexpr_instr_t), 8 B). Four widgets: 512 B
unpooled (4 * 128), 128 B pooled (1 * 128) - 384 B, 75%, for this fixture.
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from render_test_util import ROOT, render_binary  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from lumilangvalues import calc  # noqa: E402

FIX = ROOT / "lumilang" / "fixtures"
DEDUP = FIX / "expr_pool_dedup.lumi.json"
PARTIAL = FIX / "expr_pool_dedup_partial.lumi.json"
NODEDUP = FIX / "expr_pool_nodedup.lumi.json"
UNRELATED = ROOT / "lumilang" / "examples" / "bar-progress" / "bar-progress.lumi.json"
SHARED_Y = "50 + 10*sin((tick%1000)/1000*360 + i*30)"


def run(exe, args):
    r = subprocess.run([str(exe)] + args, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"render: exit {r.returncode}\n{r.stdout}\n{r.stderr}")
    return r.stdout


def events(out, tag_name):
    """Every `@@<tag_name> {...}` line, parsed, in order."""
    hits = []
    for line in out.splitlines():
        if line.startswith(f"@@{tag_name} "):
            hits.append(json.loads(line[len(tag_name) + 3:]))
    return hits


def check_counts(exe):
    """Part 1: dedup vs. no-dedup entry counts, same structure, only the
    y-formula's identity differs."""
    ded = events(run(exe, ["--size", "320x240", "--no-tree", "--doc", str(DEDUP),
                          "--state", "{}"]), "EXPRPOOL")
    nod = events(run(exe, ["--size", "320x240", "--no-tree", "--doc", str(NODEDUP),
                          "--state", "{}"]), "EXPRPOOL")
    ded_open = next(e for e in ded if e["tag"] == "open")["entries"]
    nod_open = next(e for e in nod if e["tag"] == "open")["entries"]
    ok = ded_open == 1 and nod_open == 4
    print(f"  entries: dedup doc (4 widgets, 1 shared y-formula) = {ded_open} "
         f"(want 1); no-dedup control (4 widgets, 4 distinct y-formulas) = "
         f"{nod_open} (want 4)")
    return ok


def check_refcount_under_valgrind(exe_path):
    """Parts 2+3 together, under valgrind: 4 -> 2 (partial teardown, entry
    survives) in one run, 4 -> 0 (full teardown, entry freed exactly at
    zero) in a second - test_pt_expr_lifecycle.py's own two-doc shape,
    applied to a shared pool entry instead of a private one."""
    if not shutil.which("valgrind"):
        print("  refcount/valgrind: SKIP (no valgrind on PATH)")
        return True
    ok = True
    for label, again_doc, want_open, want_again in (
        ("partial teardown (4 -> 2, entry survives)", PARTIAL, 4, 2),
        ("full teardown (4 -> 0, entry freed)", UNRELATED, 4, 0),
    ):
        cmd = ["valgrind", "--track-origins=yes", "--error-exitcode=99", str(exe_path),
               "--size", "320x240", "--tick", "20000", "--no-tree",
               "--doc", str(DEDUP), "--state", "{}",
               "--expr-pool-ref", SHARED_Y,
               "--again-doc", str(again_doc), "--again"]
        r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
        if r.returncode == 99:
            print(f"  FAIL: valgrind found errors during {label}:\n{r.stderr}")
            ok = False
            continue
        if r.returncode != 0:
            sys.exit(f"render (under valgrind): exit {r.returncode}\n{r.stdout}\n{r.stderr}")
        refs = events(r.stdout, "EXPRPOOLREF")
        got_open = next(e for e in refs if e["tag"] == "open")["refcount"]
        got_again = next(e for e in refs if e["tag"] == "again")["refcount"]
        good = got_open == want_open and got_again == want_again
        ok = ok and good
        print(f"  {label}: refcount open={got_open} (want {want_open}), "
             f"again={got_again} (want {want_again}) - valgrind clean")
    return ok


REPEAT_TIP = "50 + (wrap(b * 7, 5) - 2) * 6 + v"


def check_repeat_template(renderer):
    """Part 4, under valgrind: 20 lines of one repeat read one state-driven expression, which the repeat's one record holds once
    for all of them, and which goes with the group."""
    if not shutil.which("valgrind"):
        print("  repeat template/valgrind: SKIP (no valgrind on PATH)")
        return True
    line = {"type": "line", "style": {"stroke-color": "#6a9f2a", "stroke-width": "0.5mm"},
            "points": [[calc("2 + b * 4"), 100], [calc(REPEAT_TIP), 0]]}
    document = {"lumilang": 1, "id": "repeat_template", "root": {"type": "box", "width": "fill", "height": "fill", "children": [
        {"type": "shapes", "width": "100%", "height": "100%", "children": [
            {"type": "repeat", "count": 20, "as": "b", "children": [line]}]}]}}
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "repeat_template.lumi.json"
        path.write_text(json.dumps(document))
        command = ["valgrind", "--track-origins=yes", "--error-exitcode=99", str(renderer),
               "--size", "320x240", "--tick", "20000", "--no-tree",
               "--doc", str(path), "--state", '{"v":0}', "--expr-pool-ref", REPEAT_TIP,
               "--again-doc", str(UNRELATED), "--again"]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
    if result.returncode == 99:
        print(f"  FAIL: valgrind found errors building a repeat of lines:\n{result.stderr}")
        return False
    if result.returncode != 0:
        sys.exit(f"render (under valgrind): exit {result.returncode}\n{result.stdout}\n{result.stderr}")
    references = events(result.stdout, "EXPRPOOLREF")
    got_open = next(event for event in references if event["tag"] == "open")["refcount"]
    got_again = next(event for event in references if event["tag"] == "again")["refcount"]
    print(f"  repeat of 20 lines: refcount open={got_open} (want 1), again={got_again} (want 0) - valgrind clean")
    return got_open == 1 and got_again == 0


def main():
    exe = render_binary(ROOT, "calculator", "320x240")
    ok1 = check_counts(exe)
    ok2 = check_refcount_under_valgrind(exe) and check_repeat_template(exe)
    if ok1 and ok2:
        print("expr pool dedup: ok (1 entry not 4 when identical, "
             "refcount tracks partial and full teardown correctly)")
        return 0
    print("expr pool dedup: FAIL")
    return 1


if __name__ == "__main__":
    sys.exit(main())
