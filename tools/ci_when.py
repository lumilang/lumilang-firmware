#!/usr/bin/env python3
"""ci_when - run a command only when the pull request changed a path it reads, or its own step. @req CI-12

    python3 tools/ci_when.py [--base SHA] [--step JOB/NAME [--traced]] PATH... -- COMMAND...
    python3 tools/ci_when.py [--base SHA] --step JOB/NAME --traced --check     a script's first line

PATH is a prefix. $CI_BASE_SHA is the base when --base is absent; with neither (a push, a lab), an
unreadable diff, a changed PATH, or an edit of the build.yml step JOB/NAME (a `parallel:` member too),
COMMAND runs and its exit status is this one's. Otherwise it prints that it did not run, and why, and
exits 0. A build.yml edit that leaves no step JOB/NAME exits 2: a renamed step would hide its own edits.
--traced takes the step's reads from tools/localgate_scope.py, where they were traced, instead of PATH;
a step it has none for runs, and says so (`localgate.py selftest` fails on it). --check runs nothing: it
exits 0 when the step must run, an error included, and 1, having said why, when it need not, so a script
can start `ci_when.py ... --check || exit 0`. A pull request event's base.sha is read as the commit its
merge commit at HEAD was built on (`merged_onto`).
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

WORKFLOW = ".github/workflows/build.yml"


def merged_onto(base):
    """base, or, when it is the pull request event's base.sha and HEAD is GitHub's merge of the PR head, that merge's
    first parent: base.sha is the base as the event stored it, and lags the main the checkout carries once main moves."""
    try:
        pull = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text())["pull_request"]
        event_base, head = pull["base"]["sha"], pull["head"]["sha"]
    except (KeyError, OSError, ValueError, TypeError):
        return base
    # cat-file reads the commit's own parent lines, which a depth-1 checkout keeps but its grafts hide from rev-parse.
    commit = subprocess.run(["git", "cat-file", "commit", "HEAD"], capture_output=True, text=True)
    if commit.returncode:
        return base
    parents = re.findall(r"^parent ([0-9a-f]{40})$", commit.stdout.partition("\n\n")[0], re.M)
    return parents[0] if base and base == event_base and parents[1:] == [head] else base


def step_named(text, job, name):
    """The step called `name` in `job` of a build.yml text, or None."""
    import ci_workflow
    for step in ci_workflow.steps((ci_workflow.parse(text).get("jobs") or {}).get(job) or {}):
        if step.get("name") == name:
            return step
    return None


def step_edited(base, step):
    """True when build.yml's step JOB/NAME differs between base and HEAD; None when HEAD has no such step."""
    try:
        import yaml  # noqa: F401
    except ImportError:
        return True   # no PyYAML on this runner (the IDF image): the step cannot be compared, so it runs
    job, _, name = step.partition("/")
    shown = [subprocess.run(["git", "show", f"{rev}:{WORKFLOW}"], capture_output=True, text=True) for rev in (base, "HEAD")]
    now = step_named(shown[1].stdout, job, name) if shown[1].returncode == 0 else None
    if now is None:
        return None
    return now != (step_named(shown[0].stdout, job, name) if shown[0].returncode == 0 else None)


def untraced(step, changed):
    """The localgate_scope group whose traced reads this diff leaves alone, or None when it touches them or has none."""
    import localgate_scope
    job, _, name = step.partition("/")
    if (job, name) not in localgate_scope.STEPS:
        print(f"ci_when: no traced reads for {step}, so it runs; {localgate_scope.retrace(job)}", file=sys.stderr)
        return None
    return localgate_scope.unaffected(job, name, changed)


def skip_reason(base, paths, step, traced=False):
    """Why COMMAND need not run, or "" when it must; exits 2 on a --step build.yml no longer has."""
    diff = subprocess.run(["git", "diff", "--name-only", base, "HEAD"], capture_output=True, text=True)
    changed = diff.stdout.split()
    if diff.returncode != 0 or any(path.startswith(tuple(paths)) for path in changed):
        return ""
    group = untraced(step, changed) if traced else None
    if traced and group is None:
        return ""
    if step and WORKFLOW in changed:
        edited = step_edited(base, step)
        if edited is None:
            print(f"ci_when: build.yml has no step {step}; name the step as build.yml does", file=sys.stderr)
            raise SystemExit(2)
        if edited:
            return ""
    reads = f"nothing {group} reads (traced in tools/localgate_scope.py)" if traced else f"nothing under {' '.join(paths)}"
    return f"this change touches {reads}" + (f" and leaves the step {step} as it was" if step else "")


def gate_reason(options, check):
    """skip_reason, "" with no base; under --check an error is "" too, since `|| exit 0` would read it as a skip."""
    if not options.base:
        return ""
    try:
        return skip_reason(merged_onto(options.base), options.paths, options.step, options.traced)
    except SystemExit:
        if not check:
            raise
        return ""


def parse(argv):
    """(options, command) from argv, or None when it names no PATH (nor --traced with --step) and no command."""
    if "--check" in argv and "--" not in argv:
        argv = [word for word in argv if word != "--check"] + ["--", "--check"]
    cut = argv.index("--")
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--base", default=os.environ.get("CI_BASE_SHA", ""))
    parser.add_argument("--step", default="")
    parser.add_argument("--traced", action="store_true")
    parser.add_argument("paths", nargs="*")
    options, command = parser.parse_args(argv[:cut]), argv[cut + 1:]
    named = command and (options.paths or options.traced) and (options.step or not options.traced)
    return (options, command) if named else None


def main():
    argv = sys.argv[1:]
    head = argv[: argv.index("--")] if "--" in argv else argv
    if "--help" in head or "-h" in head or ("--" not in argv and "--check" not in argv):
        print(__doc__)
        return 0 if "--help" in head or "-h" in head else 2
    parsed = parse(argv)
    if parsed is None:
        print("ci_when: name a PATH, or --traced with --step, and a command after --", file=sys.stderr)
        return 2
    options, command = parsed
    reason = gate_reason(options, command == ["--check"])
    if command == ["--check"]:
        if reason:
            print(f"skipped: {reason}; main runs it")
        return 1 if reason else 0
    if reason:
        print(f"skipped: {reason}; main runs it ({' '.join(command)[:80]})")
        return 0
    return subprocess.call(command)


if __name__ == "__main__":
    sys.exit(main())
