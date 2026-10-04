#!/usr/bin/env python3
"""ci_when runs where it can break and says so where it does not. @req CI-12"""
import os
import subprocess
import sys
from pathlib import Path

TOOL = Path(__file__).resolve().parent / "ci_when.py"
ROOT = TOOL.parent.parent


def run(base, paths, cmd="echo ran"):
    r = subprocess.run([sys.executable, str(TOOL), *(["--base", base] if base else []), *paths, "--", *cmd.split()],
                       capture_output=True, text=True, cwd=ROOT, env={k: v for k, v in os.environ.items() if k != "CI_BASE_SHA"})
    return r.returncode, r.stdout


def git(*args):
    r = subprocess.run(["git", *args], capture_output=True, text=True, cwd=ROOT)
    return r.stdout.split() if r.returncode == 0 else []


head = git("rev-parse", "HEAD")[0]
parent = git("rev-parse", "HEAD~1")
changed = git("diff", "--name-only", "HEAD~1", "HEAD")
cases = [
    ("no base: runs", run("", ["nothing/"]), lambda rc, out: out.strip() == "ran"),
    ("unreadable base: runs", run("0" * 40, ["nothing/"]), lambda rc, out: out.strip() == "ran"),
    ("nothing changed since HEAD: skips, says why", run(head, ["tools/"]), lambda rc, out: rc == 0 and out.startswith("skipped:")),
    ("its exit status is the command's", run("", ["x/"], "false"), lambda rc, out: rc == 1),
]
if parent and changed:
    cases.append(("a changed path: runs", run(parent[0], [changed[0]]), lambda rc, out: out.strip() == "ran"))
bad = [name for name, got, ok in cases if not ok(*got)]
for name, _, _ in cases:
    print(("FAIL " if name in bad else "ok   ") + name)
sys.exit(1 if bad else 0)
