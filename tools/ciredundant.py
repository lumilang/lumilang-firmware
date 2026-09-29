#!/usr/bin/env python3
"""ciredundant: a step that runs what a `needs:` job already ran on the same commit.

    python3 tools/ciredundant.py check      exit 1, naming each repeat
    python3 tools/ciredundant.py selftest   a repeat fires; an install, a guarded step and a job that may skip do not

@req CI-18
"""
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
SETUP = ("pip install", "python3 -m pip", "npm ci", "npm install", "apt-get", "sudo ", "echo ", "cd ")


def commands(step):
    """A step's script without comments or blank lines; () for a step that only installs or prints."""
    lines = tuple(l.strip() for l in (step.get("run") or "").splitlines() if l.strip() and not l.strip().startswith("#"))
    return () if all(l.startswith(SETUP) for l in lines) else lines


def needed(jobs, name):
    """Every job `name` needs, directly or through another, that always runs (no job-level `if`)."""
    out = set()
    direct = jobs[name].get("needs") or []
    for n in [direct] if isinstance(direct, str) else direct:
        if "if" not in jobs[n]:
            out.add(n)
        out |= needed(jobs, n)
    return out


def repeats(workflow):
    """(job, step, needed job, its step) for each unguarded step of a needed job whose script another job repeats."""
    jobs = workflow.get("jobs", {})
    found = []
    scripts = {n: [(commands(s), s) for s in j.get("steps", [])] for n, j in jobs.items()}
    for name in jobs:
        ran = {c: (n, s.get("name")) for n in needed(jobs, name) for c, s in scripts[n] if c and "if" not in s}
        found += [(name, s.get("name"), *ran[c]) for c, s in scripts[name] if c in ran]
    return found


def check(paths):
    bad = [(p.name, *r) for p in paths for r in repeats(yaml.safe_load(p.read_text()))]
    for f, job, step, other, theirs in bad:
        print(f"{f}: job {job} step '{step}' repeats '{theirs}' of needed job {other}; drop this copy")
    return int(bool(bad))


def selftest():
    a = {"jobs": {"logic": {"steps": [{"name": "t", "run": "python3 x.py"}, {"run": "npm ci"}, {"name": "g", "if": "c", "run": "python3 g.py"}]},
                  "maybe": {"if": "c", "steps": [{"name": "m", "run": "python3 m.py"}]},
                  "e2e": {"needs": ["logic", "maybe"], "steps": [{"name": "t2", "run": "python3 x.py"}, {"run": "npm ci"},
                                                                {"run": "python3 g.py"}, {"run": "python3 m.py"}]}}}
    got = repeats(a)
    assert got == [("e2e", "t2", "logic", "t")], got
    print("ciredundant selftest: ok")
    return 0


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "selftest":
        sys.exit(selftest())
    if cmd == "check":
        sys.exit(check(sorted((ROOT / ".github" / "workflows").glob("*.yml"))))
    sys.exit(__doc__)
