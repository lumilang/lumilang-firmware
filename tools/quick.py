#!/usr/bin/env python3
"""quick - the edit loop's answer in about ten seconds, on the working tree as it is.

    python3 tools/quick.py [--base REF] [--verbose]     REF: origin/main

Runs CI's lint ratchets that take a second or two (ruff, complexcheck, commentcheck) and namecheck
(advisory), then the host tests of CI's `logic` and `validate` jobs whose script names a changed file or
its `test_` twin, until BUDGET seconds are spent. Committed, staged, unstaged and untracked files all
count as changed. It names what it does not run: the rest of the pre-push gate's declared set, and the
steps left to CI (--verbose). By default only a failure and the last line print. It grades this tree, not the merge with main; the pre-push gate grades that.
"""
import argparse
import subprocess
import sys
import time
from pathlib import Path

import localgate

BUDGET = 10
QUICK = ("Python, as far as a reader can check it", "Complexity, held where it is", "Comments, held to one paragraph")
NAMECHECK = ("namecheck (advisory)", "run", "python3 tools/namecheck.py check", {}, ["bash"])


def changed_files(root, base):
    """Every path that differs from the merge base with `base`, untracked files included."""
    def git(*args):
        return subprocess.run(["git", "-C", str(root), *args], capture_output=True, text=True, check=True).stdout.split()
    return sorted(set(git("diff", "--name-only", base + "...HEAD") + git("diff", "--name-only", "HEAD")
                      + git("ls-files", "--others", "--exclude-standard")))


def run_checks(root, checks, start, verbose=False):
    """Run each (name, action, script, environment, shell) while BUDGET lasts from `start`; the failures."""
    failed = 0
    for name, _, body, environment, shell in checks:
        left = BUDGET - (time.monotonic() - start)
        status, out = (None, "") if left <= 0 else localgate.run_step(root, body, environment, shell, left)[:2]
        if status is None:
            print(f"LEFT TO CI     {name} - quick's {BUDGET}s ran out")
            continue
        if status or verbose:
            print(f"{'PASS' if status == 0 else 'FAIL'}  {name}")
        if status:
            failed += 1
            print("\n".join("      " + line for line in out.splitlines()[-60:]))
    return failed


def select(jobs, workflow_environment, changed):
    """(the quick ratchets, the host tests the diff names, the rest of the declared set, how many steps are CI's)."""
    steps = [(job, step) for job, definition in jobs.items()
             for step in localgate.plan(job, definition, workflow_environment) if step[1] == "run"]
    ratchets = [step for _, step in steps if step[0] in QUICK]
    named = [step for job, step in steps if step[0] not in localgate.DECLARED[job] and localgate.names_a_change(step[2], changed)]
    rest = [step[0] for job, step in steps
            if step[0] in localgate.DECLARED[job] and step[0] not in QUICK and not localgate.is_setup(step[2])]
    return ratchets, named, rest, len(steps) - len(rest) - len(ratchets) - len(named)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--base", default="origin/main", help="what the change is measured against")
    parser.add_argument("--verbose", action="store_true", help="also print each passed step and every step it leaves out")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    start = time.monotonic()
    changed = changed_files(root, args.base)
    doc, jobs = localgate.load(root)
    ratchets, named, rest, others = select(jobs, doc.get("env", {}), changed)
    failed = run_checks(root, ratchets + [NAMECHECK] + named, start, args.verbose)
    if args.verbose:
        print(f"LEFT TO PRE-PUSH  {'; '.join(dict.fromkeys(rest))}")
        print(f"LEFT TO CI     {others} other steps of logic and validate")
    print(f"quick: {len(changed)} changed file(s), {'blocked' if failed else 'passed'} in {time.monotonic() - start:.1f}s")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
