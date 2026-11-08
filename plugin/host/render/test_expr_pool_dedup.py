#!/usr/bin/env python3
"""@req UI-44 - a line's point expressions share their document's compile table
(UI-58): one compile per source text, owned by the table and freed with it.

  1. Dedup: 4 widgets sharing one points-expr source hold ONE compile
     (@@EXPRS), against 4 structurally identical widgets with 4 distinct
     sources, which hold 4.
  2. A swap to a document that still reads the source holds its own one
     compile, and the old document's is gone (valgrind-clean).
  3. A swap to a document that does not read it holds none: freed with the
     table, not before (a use-after-free) and not after (a leak).
  4. A shapes group's repeat of 20 lines, whose tip reads state, holds the
     one compile and frees it with the document.

    python3 plugin/host/render/test_expr_pool_dedup.py

Needs valgrind for 2-4 - a lab tool, skips itself, loudly, if it is not on
PATH, the convention test_pt_expr_lifecycle.py/test_flow_lifecycle.py use.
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
SHARED_Y = "{50 + 10*sin((g.uptime%1000)/1000*360 + i*30)}"   # as the fixtures write it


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
    """Part 1: the compiles of the dedup and the no-dedup document, same structure, only the y-formula's identity differs."""
    shared = events(run(exe, ["--size", "320x240", "--no-tree", "--doc", str(DEDUP), "--state", "{}"]), "EXPRS")
    distinct = events(run(exe, ["--size", "320x240", "--no-tree", "--doc", str(NODEDUP), "--state", "{}"]), "EXPRS")
    shared_open = next(event for event in shared if event["tag"] == "open")["entries"]
    distinct_open = next(event for event in distinct if event["tag"] == "open")["entries"]
    print(f"  compiles: dedup doc (4 widgets, 1 shared y-formula) = {shared_open} (want 1); "
          f"no-dedup control (4 widgets, 4 distinct y-formulas) = {distinct_open} (want 4)")
    return shared_open == 1 and distinct_open == 4


def compiles_under_valgrind(renderer, doc, state, source, again_doc, label):
    """The compiles of `source` with `doc` up and after a swap to `again_doc`, valgrind-clean; None on a valgrind error."""
    command = ["valgrind", "--track-origins=yes", "--error-exitcode=99", str(renderer), "--size", "320x240", "--tick",
               "20000", "--no-tree", "--doc", str(doc), "--state", state, "--expr-ref", source, "--again-doc", str(again_doc),
               "--again"]
    result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
    if result.returncode == 99:
        print(f"  FAIL: valgrind found errors during {label}:\n{result.stderr}")
        return None
    if result.returncode != 0:
        sys.exit(f"render (under valgrind): exit {result.returncode}\n{result.stdout}\n{result.stderr}")
    references = events(result.stdout, "EXPRREF")
    return tuple(next(event for event in references if event["tag"] == tag)["compiles"] for tag in ("open", "again"))


def check_swaps_under_valgrind(renderer):
    """Parts 2 and 3: a swap to a document that reads the formula too, and to one that does not."""
    if not shutil.which("valgrind"):
        print("  swaps/valgrind: SKIP (no valgrind on PATH)")
        return True
    ok = True
    for label, again_doc, want in (("swap to a document reading it (1 -> its own 1)", PARTIAL, (1, 1)),
                                   ("swap to one not reading it (1 -> 0)", UNRELATED, (1, 0))):
        got = compiles_under_valgrind(renderer, DEDUP, "{}", SHARED_Y, again_doc, label)
        ok = ok and got == want
        print(f"  {label}: compiles open, again = {got} (want {want}) - valgrind clean")
    return ok


REPEAT_TIP = "50 + (wrap(b * 7, 5) - 2) * 6 + v"


def check_repeat_template(renderer):
    """Part 4, under valgrind: 20 lines of one repeat read one state-driven expression, compiled once for all of them,
    which goes with the document."""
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
        got = compiles_under_valgrind(renderer, path, '{"v":0}', calc(REPEAT_TIP), UNRELATED, "a repeat of lines")
    print(f"  repeat of 20 lines: compiles open, again = {got} (want (1, 0)) - valgrind clean")
    return got == (1, 0)


def main():
    exe = render_binary(ROOT, "calculator", "320x240")
    ok1 = check_counts(exe)
    ok2 = check_swaps_under_valgrind(exe) and check_repeat_template(exe)
    if ok1 and ok2:
        print("expr dedup: ok (1 compile not 4 when identical, freed with its document)")
        return 0
    print("expr dedup: FAIL")
    return 1


if __name__ == "__main__":
    sys.exit(main())
