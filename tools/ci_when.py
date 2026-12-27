#!/usr/bin/env python3
"""ci_when - run a command only when the pull request changed a path it reads, or its own step. @req CI-12

    python3 tools/ci_when.py [--performance] [--base SHA] [--step JOB/NAME]... [--job JOB]... [--traced] [--reads FILE]... PATH... -- COMMAND...
    python3 tools/ci_when.py [--performance] [--base SHA] --step JOB/NAME --traced --check     a script's first line
    ... --step JOB/NAME --kept DIR [--kept DIR]...     a step that builds into a tree a runner keeps between jobs

PATH is a prefix; one through a link into a submodule (lumilang/examples/) also reads that submodule's pin. $CI_BASE_SHA is the base when --base is absent; with neither (a push, a lab), an
unreadable diff, a changed PATH, or an edit of the build.yml step JOB/NAME (a `parallel:` member too),
COMMAND runs and its exit status is this one's. Otherwise it prints that it did not run, and why, and
exits 0. A build.yml edit that leaves no step JOB/NAME exits 2: a renamed step would hide its own edits.
--step repeats: an edit of any step it names runs COMMAND (--traced and --kept take one). --job JOB, for a gate that decides a
whole job: an edit of any step or setting of build.yml's job JOB runs COMMAND. --check --github-output writes run=true or
run=false to $GITHUB_OUTPUT and exits 0, for a gate step whose `id` the job's other steps read.
--reads FILE adds the PATHs FILE lists, one a line (# starts a comment), and FILE itself: one list several steps share.
--traced takes the step's reads from tools/localgate_scope.py, where they were traced, instead of PATH;
a step it has none for runs, and says so (`localgate.py selftest` fails on it). A traced logic step reads `DIR/+` for a
directory it listed (an entry added or removed there runs it), and judges a build.yml edit by its own text and its job's
frame (job_frame), not by every edit under .github/ (localgate_scope.self_of); so does a traced OS or Android step. --check runs nothing: it
exits 0 when the step must run, an error included, and 1, having said why, when it need not, so a script
can start `ci_when.py ... --check || exit 0`. A pull request event's base.sha is read as the commit its
merge commit at HEAD was built on (`merged_onto`).
--performance marks a performance gate (a cost ratchet, a benchmark bound): a pull request carrying the label
`run-perf-gates` when it was pushed runs it whatever the diff, and so does a push, a scheduled run and a dispatch
(whatever --base says); otherwise the diff decides, as for any step. A decision that crashes runs the step, says so,
and for --check exits 0: a crash is never read as a skip (CI-12).
On a pull request, a step its job's look-up step lists that must run by the diff is still skipped when it passed on an
earlier head on exactly these inputs (tools/ci_verdict.py); otherwise the job's keep step keeps this pass if the job passes.
--kept DIR: the step builds into DIR, kept on the runner for the next job of any branch; a skip also needs DIR's record
to say it was built from this checkout's bytes on every path the step reads, and every DIR to exist (tools/ci_kept.py), otherwise it runs.
"""
import argparse
import functools
import json
import os
import re
import subprocess
import sys
from pathlib import Path

WORKFLOW = ".github/workflows/build.yml"
PERFORMANCE_LABEL = "run-perf-gates"
FULL_RUN_EVENTS = ("push", "merge_group", "schedule", "workflow_dispatch")   # a performance gate runs on every one of these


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


def pointers(paths):
    """The submodules whose files `paths` name through a tracked link at the root (`lumilang` -> lumilang-engine/lumilang):
    git shows a moved pin as the submodule's own path, never as a path under the link. @req CI-12 CI-61"""
    links = {path.partition("/")[0] for path in paths} - {""}
    return sorted({os.readlink(link).partition("/")[0] for link in links if os.path.islink(link)})


def step_named(workflow, job, name):
    """The step called `name` in `job` of a parsed build.yml, or None."""
    import ci_workflow
    for step in ci_workflow.steps((workflow.get("jobs") or {}).get(job) or {}):
        if step.get("name") == name:
            return step
    return None


def builds_for_others(job, step):
    """True when a later step of the job uses what this step makes or sets: a shared build (ci_trace.SHARED), a producer
    (ci_verdict.PRODUCERS), a tree it keeps (--kept) or state it writes for the steps after it."""
    import ci_trace
    import ci_verdict
    run, name = str(step.get("run", "")), step.get("name") or ""
    return name in ci_trace.SHARED or f"{job}/{name}" in ci_verdict.PRODUCERS or "--kept" in run or bool(ci_verdict.WRITES_STATE.search(run))


def job_frame(workflow, job):
    """What a traced step of `job` runs inside besides its own text: the job's settings, every step its gate does not decide
    (checkout, installs, the derived headers), every step that builds what the others use, and the workflow's env and defaults."""
    found = (workflow.get("jobs") or {}).get(job)
    if found is None:
        return None
    import ci_workflow
    settings = {key: value for key, value in found.items() if key != "steps"}
    around = [step for step in ci_workflow.steps(found) if "--traced" not in str(step.get("run", "")) or builds_for_others(job, step)]
    return {"settings": settings, "around": around, "env": workflow.get("env"), "defaults": workflow.get("defaults")}


@functools.lru_cache(maxsize=None)
def workflows(base):
    """build.yml parsed at base and at HEAD ({} where it is missing); once per base, since tools/ci_shard.py idle asks per step."""
    import ci_workflow
    shown = [subprocess.run(["git", "show", f"{rev}:{WORKFLOW}"], capture_output=True, text=True) for rev in (base, "HEAD")]
    return tuple(ci_workflow.parse(show.stdout) if show.returncode == 0 else {} for show in shown)


def workflow_edited(base, steps, jobs=(), frames=()):
    """True when one of build.yml's steps JOB/NAME, one of its jobs JOB (any step or setting of it), or the frame of a job in
    `frames` (job_frame) differs between base and HEAD; exits 2 on one HEAD's build.yml no longer has."""
    try:
        import yaml  # noqa: F401
    except ImportError:
        return True   # no PyYAML on this runner (the IDF image): the step cannot be compared, so it runs
    then, now = workflows(base)
    pairs = [(f"step {step}", lambda flow, step=step: step_named(flow, *step.partition("/")[::2])) for step in steps]
    pairs += [(f"job {job}", lambda flow, job=job: (flow.get("jobs") or {}).get(job)) for job in jobs]
    pairs += [(f"job {job}", lambda flow, job=job: job_frame(flow, job)) for job in frames]
    edited = False
    for what, find in pairs:
        current = find(now)
        if current is None:
            print(f"ci_when: build.yml has no {what}; name it as build.yml does", file=sys.stderr)
            raise SystemExit(2)
        edited = edited or current != find(then)
    return edited


def untraced(step, changed, added=None):
    """The localgate_scope group whose traced reads this diff leaves alone, or None when it touches them or has none."""
    import localgate_scope
    job, _, name = step.partition("/")
    if (job, name) not in localgate_scope.STEPS:
        print(f"ci_when: no traced reads for {step}, so it runs; {localgate_scope.retrace(job)}", file=sys.stderr)
        return None
    return localgate_scope.unaffected(job, name, changed, added, frame_compared=True)


def framed(step, traced):
    """The job whose frame a traced step's build.yml check compares too (localgate_scope.self_of narrowed what starts it)."""
    if not traced:
        return ()
    import localgate_scope
    job, _, name = step.partition("/")
    return (job,) if localgate_scope.self_of(job, name, True) is not localgate_scope.SELF else ()


@functools.lru_cache(maxsize=None)
def diff_of(base):
    """(changed, added) between base and HEAD, or None when git cannot say. `added` holds the paths added or removed, and each
    directory only one side has (made by an added path, emptied by a removed one): what a listing of its parent would see.
    Both carry those directories."""
    diff = subprocess.run(["git", "diff", "--name-status", "--no-renames", base, "HEAD"], capture_output=True, text=True)
    if diff.returncode != 0:
        return None
    rows = [line.split("\t") for line in diff.stdout.splitlines() if "\t" in line]
    changed = [row[-1] for row in rows]
    added = {row[-1] for row in rows if not row[0].startswith("M")}
    if added:
        listed = [subprocess.run(["git", "ls-tree", "-r", "-d", "--name-only", rev], capture_output=True, text=True) for rev in (base, "HEAD")]
        if any(listing.returncode != 0 for listing in listed):
            return None
        then, now = (set(listing.stdout.splitlines()) for listing in listed)
        new = {path.rsplit("/", depth)[0] for path in added for depth in range(1, path.count("/") + 1)} - (then & now)
        changed += sorted(new)
        added |= new
    return tuple(changed), frozenset(added)


def reads_of(step, paths, traced):
    """Whether a path is one the step reads: its traced reads, or a PATH prefix."""
    if not traced:
        return lambda path: path.startswith(tuple(paths))
    import localgate_scope
    job, _, name = step.partition("/")
    _, reads, ignore = localgate_scope.STEPS[job, name]
    reads = [*reads, *pointers(reads)]
    hit = localgate_scope.touches
    return lambda path: any(hit(path, read) for read in reads) and not any(hit(path, skip) for skip in ignore)


def kept_foreign(step, kept, paths, traced):
    """True, having said why, when a tree the runner kept was built from other bytes of a path the step reads."""
    import ci_kept
    foreign = ci_kept.mismatch(step, kept, reads_of(step, paths, traced))
    if foreign:
        print(f"ci_when: {foreign}, so {step} runs", file=sys.stderr)
    return bool(foreign)


def skip_said(paths, steps, group, jobs=()):
    """The skip's reason: what the change leaves alone."""
    reads = f"nothing {group} reads (traced in tools/localgate_scope.py)" if group is not None else f"nothing under {' '.join(paths)}"
    left = [f"the step {step}" for step in steps] + [f"the job {job}" for job in jobs]
    return f"this change touches {reads}" + (f" and leaves {', '.join(left)} as it was" if left else "")


def skip_reason(base, paths, steps, traced=False, kept=(), jobs=()):
    """Why COMMAND need not run, or "" when it must; exits 2 on a --step or --job build.yml no longer has."""
    step = steps[0] if len(steps) == 1 else ""
    diff = diff_of(base)
    if diff is None:
        return ""
    changed, added = diff
    if any(path.startswith(tuple(paths)) for path in changed):
        return ""
    group = untraced(step, changed, added) if traced else None
    if traced and group is None:
        return ""
    if (steps or jobs) and WORKFLOW in changed and workflow_edited(base, steps, jobs, framed(step, traced)):
        return ""
    if kept and kept_foreign(step, kept, paths, traced):
        return ""
    return skip_said(paths, steps, group, jobs)


def performance_wanted():
    """Why a performance gate runs whatever the diff, or "": a push, a scheduled run or a dispatch, a pull request labelled
    run-perf-gates when pushed, or one whose labels cannot be read."""
    event = os.environ.get("GITHUB_EVENT_NAME", "")
    if event in FULL_RUN_EVENTS:
        return f"a {event} run runs every performance gate"
    if event != "pull_request":
        return ""
    try:
        labels = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text())["pull_request"]["labels"]
        named = {label["name"] for label in labels}
    except (KeyError, OSError, ValueError, TypeError):
        return "the pull request's labels could not be read"
    return f"the pull request carries the {PERFORMANCE_LABEL} label" if PERFORMANCE_LABEL in named else ""


def gate_reason(options, check):
    """skip_reason, "" with no base; under --check an error is "" too, since `|| exit 0` would read it as a skip."""
    if options.performance:
        wanted = performance_wanted()
        if wanted:
            print(f"ci_when: {wanted}", file=sys.stderr)
            return ""
    if not options.base:
        return ""
    listed = (line.partition("#")[0].strip() for read in options.reads for line in Path(read).read_text().splitlines())
    paths = options.paths + [path for path in listed if path] + options.reads
    paths += pointers(paths)
    try:
        return skip_reason(merged_onto(options.base), paths, options.step, options.traced, options.kept, options.job)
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
    parser.add_argument("--step", action="append", default=[])
    parser.add_argument("--traced", action="store_true")
    parser.add_argument("--performance", action="store_true")
    parser.add_argument("--kept", action="append", default=[])
    parser.add_argument("--reads", action="append", default=[])
    parser.add_argument("--job", action="append", default=[])
    parser.add_argument("--github-output", action="store_true")
    parser.add_argument("paths", nargs="*")
    options, command = parser.parse_args(argv[:cut]), argv[cut + 1:]
    named = command and (options.paths or options.reads or options.traced) and (len(options.step) == 1 or not (options.traced or options.kept))
    return (options, command) if named else None


def decide(options, check):
    """gate_reason, failing closed: any crash of the decision is "" (the step runs), said on stderr, never an exit 1 that
    `ci_when.py ... --check || exit 0` would read as a skip."""
    try:
        return gate_reason(options, check)
    except Exception as error:   # noqa: BLE001 - whatever broke, the answer is to run
        print(f"ci_when: the run-or-skip decision crashed ({type(error).__name__}: {error}), so this step runs", file=sys.stderr)
        return ""


def reuse(options):
    """Why the step need not run on a pull request: it passed on these exact inputs on an earlier head (ci_verdict.py), or ""."""
    if len(options.step) != 1 or options.performance or options.kept or options.job or options.github_output:
        return ""
    try:
        import ci_verdict
        base = merged_onto(options.base) if options.base else ""
    except Exception as error:   # noqa: BLE001 - whatever broke, the step runs
        print(f"ci_when: the reuse look-up could not start ({type(error).__name__}: {error}), so this step runs", file=sys.stderr)
        return ""
    return ci_verdict.reused(options.step[0], {"traced": options.traced, "paths": options.paths, "reads": options.reads}, base)


def answer(options, command, reason):
    """Run COMMAND, or say why not; under --check the exit status (or, with --github-output, the run= line) is the answer."""
    where = f"main, the nightly run, a dispatch and the {PERFORMANCE_LABEL} label run it" if options.performance else \
        "the nightly run runs it" if os.environ.get("GITHUB_EVENT_NAME") == "push" else "main runs it"
    if command != ["--check"]:
        if reason:
            print(f"skipped: {reason}; {where} ({' '.join(command)[:80]})")
            return 0
        return subprocess.call(command)
    if reason:
        print(f"skipped: {reason}; {where}")
    if not options.github_output:
        return 1 if reason else 0
    with open(os.environ["GITHUB_OUTPUT"], "a") as output:
        output.write(f"run={'false' if reason else 'true'}\n")
    return 0


def main():
    argv = sys.argv[1:]
    head = argv[: argv.index("--")] if "--" in argv else argv
    if "--help" in head or "-h" in head or ("--" not in argv and "--check" not in argv):
        print(__doc__)
        return 0 if "--help" in head or "-h" in head else 2
    parsed = parse(argv)
    if parsed is None:
        print("ci_when: name a PATH, or --traced with one --step, and a command after --; --kept needs one --step", file=sys.stderr)
        return 2
    options, command = parsed
    reason = decide(options, command == ["--check"]) or reuse(options)
    if options.kept:
        import ci_kept
        ci_kept.note(options.step[0], options.kept)   # ran or vouched for: the park step records it
    return answer(options, command, reason)


if __name__ == "__main__":
    sys.exit(main())
