#!/usr/bin/env python3
"""ci_when runs where it can break and says so where it does not. @req CI-12"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

TOOL = Path(__file__).resolve().parent / "ci_when.py"
ROOT = TOOL.parent.parent


def run(base, paths, command="echo ran", step="", directory=ROOT, traced=False, path=""):
    tail = ["--check"] if command == "--check" else ["--", *command.split()]
    result = subprocess.run([sys.executable, str(TOOL), *(["--base", base] if base else []), *(["--step", step] if step else []),
                             *(["--traced"] if traced else []), *paths, *tail], capture_output=True, text=True, cwd=directory,
                            env={**{name: value for name, value in os.environ.items() if name != "CI_BASE_SHA"},
                                 **({"PYTHONPATH": path} if path else {})})
    return result.returncode, result.stdout


FLOW = """jobs:
  a:
    steps:
      - {name: s, run: "true"}
      - parallel:
          - {name: p, run: "true"}
      - {name: t, run: "true"}
"""


def step_cases():
    """--step against a throwaway repository: an edit of the step runs it, an edit of another does not."""
    with tempfile.TemporaryDirectory(prefix="ci-when-") as scratch:
        def commit(text, on=None):
            if on:
                subprocess.run(["git", "checkout", "-q", on], cwd=scratch, check=True)
            Path(scratch, ".github/workflows").mkdir(parents=True, exist_ok=True)
            Path(scratch, ".github/workflows/build.yml").write_text(text)
            subprocess.run(["git", "add", "-A"], cwd=scratch, check=True)
            subprocess.run(["git", "-c", "user.email=t@t", "-c", "user.name=t", "commit", "-q", "-m", "x"], cwd=scratch, check=True)
            return subprocess.run(["git", "rev-parse", "HEAD"], cwd=scratch, capture_output=True, text=True, check=True).stdout.strip()
        subprocess.run(["git", "init", "-q"], cwd=scratch, check=True)
        base = commit(FLOW)
        commit(FLOW.replace('name: s, run: "true"', 'name: s, run: "false"'), on=base)
        yield "its own step edited: runs", run(base, ["x/"], step="a/s", directory=scratch), lambda status, out: out.strip() == "ran"
        yield "another step edited: skips", run(base, ["x/"], step="a/t", directory=scratch), lambda status, out: out.startswith("skipped:")
        commit(FLOW.replace('name: p, run: "true"', 'name: p, run: "false"'), on=base)
        yield "a parallel member edited: runs", run(base, ["x/"], step="a/p", directory=scratch), lambda status, out: out.strip() == "ran"
        yield "a step build.yml no longer has: exits 2", run(base, ["x/"], step="a/gone", directory=scratch), lambda status, out: status == 2
        yield ("--check on a step build.yml no longer has: exits 0, so the step runs",
               run(base, ["x/"], "--check", step="a/gone", directory=scratch), lambda status, out: status == 0)
        blocker = Path(scratch, "noyaml")
        blocker.mkdir()
        (blocker / "yaml.py").write_text("raise ImportError('no PyYAML here')\n")
        yield ("no PyYAML, as on the IDF image: a step whose build.yml may have changed runs",
               run(base, ["x/"], step="a/t", directory=scratch, path=str(blocker)), lambda status, out: out.strip() == "ran")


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
cases += list(step_cases())
TRACED = "os-e2e/Nine documents at five geometries lay out the way they did"
cases += [("--check on a diff outside its traced reads: exits 1, says why", run(head, [], "--check", step=TRACED, traced=True),
           lambda status, out: status == 1 and out.startswith("skipped:")),
          ("--check with no base: exits 0, so the step runs", run("", [], "--check", step=TRACED, traced=True),
           lambda status, out: status == 0),
          ("--traced on a step nothing traced: runs, it is never skipped", run(head, [], step="os-e2e/no such step", traced=True),
           lambda status, out: status == 0 and out.strip() == "ran"),
          ("--check on a step nothing traced: exits 0, so the step runs", run(head, [], "--check", step="os-e2e/no such step", traced=True),
           lambda status, out: status == 0)]
cases.append(("ci_workflow, the one reader of build.yml, is shown able to fail",
              (subprocess.run([sys.executable, str(ROOT / "tools/ci_workflow.py"), "selftest"], capture_output=True, text=True).returncode, ""),
              lambda status, out: status == 0))
bad = [name for name, got, ok in cases if not ok(*got)]
for name, _, _ in cases:
    print(("FAIL " if name in bad else "ok   ") + name)
sys.exit(1 if bad else 0)
