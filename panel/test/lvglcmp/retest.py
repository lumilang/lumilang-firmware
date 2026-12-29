#!/usr/bin/env python3
"""retest.py - every figure of the lvglcmp suite, measured again from a fresh build, in one command.

    python3 panel/test/lvglcmp/retest.py <outdir> [--update] [--versus]    # in a lab: valgrind, npm ci

Stages, each a failure of the whole run when it fails:
  build     the LumiLang, lvgl and own binaries (build.py), with the font tables checked in each
  suite     suite.py: every scenario on every arm, against baseline.json
  lists     lists.py: long lists, scrolled by a finger
  siblings  siblings.py: what K instances of one component cost
  rate      rate.py: what a LumiLang document costs a second (against rate_baseline.json; no LVGL side)
  drawing   versus/drawing/drawing.py measure: clips, repeats, components, gradients, arcs, shadows
  versus    with --versus, versus/versus.py all: the comparison page's figures (ESP-IDF and QEMU too)

Writes <outdir>/results.json, lists.json, siblings.json, drawing/drawing.json, report.md and a log a stage. `--update` writes baseline.json and
rate_baseline.json from this run; without it a figure past its baseline fails the run. No figure is read from an earlier run.
@req MEA-25
"""
import argparse
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def stages(out, update, versus):
    """(name, argv) in order."""
    bins, results = out / "bin", out / "results.json"
    check = ["suite.py", "check", bins, "--json", results] + (["--update"] if update else [])
    yield "build", ["build.py", bins, "os"]
    yield "suite", check
    yield "report", ["suite.py", "markdown", results, "--out", out / "report.md"]
    yield "lists", ["lists.py", bins, "--json", out / "lists.json"]
    yield "siblings", ["siblings.py", bins, "--json", out / "siblings.json"]
    yield "rate", ["rate.py", "--update" if update else "--check"]
    yield "drawing", ["versus/drawing/drawing.py", "measure", "--out", out / "drawing"]
    if versus:
        yield "versus", ["versus/versus.py", "all", "--out", out / "versus"]


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("outdir", type=Path)
    parser.add_argument("--update", action="store_true", help="write this run's figures as the baselines")
    parser.add_argument("--versus", action="store_true", help="the comparison page's figures too")
    options = parser.parse_args()
    out = options.outdir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    failed = []
    for name, (script, *arguments) in stages(out, options.update, options.versus):
        log = out / f"{name}.log"
        with open(log, "w") as sink:
            code = subprocess.run([sys.executable, str(HERE / script), *map(str, arguments)], stdout=sink, stderr=subprocess.STDOUT).returncode
        print(f"{'ok  ' if not code else 'FAIL'} {name:9s} {log}", flush=True)
        if code:
            failed.append(name)
            if name == "build":
                break
    sys.exit(f"failed: {', '.join(failed)}" if failed else 0)


if __name__ == "__main__":
    main()
