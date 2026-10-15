#!/usr/bin/env python3
"""ci_when - run a command only when the pull request changed a path it reads, or its own step. @req CI-12

    python3 tools/ci_when.py [--base SHA] [--step JOB/NAME] PATH... -- COMMAND...

PATH is a prefix. $CI_BASE_SHA is the base when --base is absent; with neither (a push, a lab), an
unreadable diff, a changed PATH, or an edit of the build.yml step JOB/NAME (a `parallel:` member too),
COMMAND runs and its exit status is this one's. Otherwise it prints that it did not run, and why, and
exits 0. A build.yml edit that leaves no step JOB/NAME exits 2: a renamed step would hide its own edits.
"""
import argparse
import os
import subprocess
import sys

WORKFLOW = ".github/workflows/build.yml"


def step_named(text, job, name):
    """The step called `name` in `job` of a build.yml text, or None."""
    import yaml
    loader = getattr(yaml, "CSafeLoader", yaml.SafeLoader)
    jobs = (yaml.load(text, Loader=loader) or {}).get("jobs") or {}
    for top in (jobs.get(job) or {}).get("steps") or []:
        for step in top.get("parallel", [top]):
            if step.get("name") == name:
                return step
    return None


def step_edited(base, step):
    """True when build.yml's step JOB/NAME differs between base and HEAD; None when HEAD has no such step."""
    job, _, name = step.partition("/")
    shown = [subprocess.run(["git", "show", f"{rev}:{WORKFLOW}"], capture_output=True, text=True) for rev in (base, "HEAD")]
    now = step_named(shown[1].stdout, job, name) if shown[1].returncode == 0 else None
    if now is None:
        return None
    return now != (step_named(shown[0].stdout, job, name) if shown[0].returncode == 0 else None)


def skip_reason(base, paths, step):
    """Why COMMAND need not run, or "" when it must; exits 2 on a --step build.yml no longer has."""
    diff = subprocess.run(["git", "diff", "--name-only", base, "HEAD"], capture_output=True, text=True)
    changed = diff.stdout.split()
    if diff.returncode != 0 or any(path.startswith(tuple(paths)) for path in changed):
        return ""
    if step and WORKFLOW in changed:
        edited = step_edited(base, step)
        if edited is None:
            print(f"ci_when: build.yml has no step {step}; name the step as build.yml does", file=sys.stderr)
            raise SystemExit(2)
        if edited:
            return ""
    return f"this change touches nothing under {' '.join(paths)}" + (f" and leaves the step {step} as it was" if step else "")


def main():
    argv = sys.argv[1:]
    if "--" not in argv or "--help" in argv[: argv.index("--")] or "-h" in argv[: argv.index("--")]:
        print(__doc__)
        return 0 if "--help" in argv or "-h" in argv else 2
    cut = argv.index("--")
    ap = argparse.ArgumentParser(add_help=False)
    ap.add_argument("--base", default=os.environ.get("CI_BASE_SHA", ""))
    ap.add_argument("--step", default="")
    ap.add_argument("paths", nargs="+")
    a = ap.parse_args(argv[:cut])
    cmd = argv[cut + 1:]
    if not cmd:
        print("ci_when: no command after --", file=sys.stderr)
        return 2
    reason = skip_reason(a.base, a.paths, a.step) if a.base else ""
    if reason:
        print(f"skipped: {reason}; main runs it ({' '.join(cmd)[:80]})")
        return 0
    return subprocess.call(cmd)


if __name__ == "__main__":
    sys.exit(main())
