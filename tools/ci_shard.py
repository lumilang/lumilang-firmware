#!/usr/bin/env python3
"""ci_shard - which shard of a split job runs a step. @req CI-23

A job that is too long for the 4-minute budget runs as N jobs side by side (build.yml `shard` matrix, CI_SHARD=i/N): today
`validate` ("lumilang documents") and `logic` ("probe logic and board data"), three parts each. Every step that does sharded work starts with `python3 tools/ci_shard.py --step JOB/NAME --check || exit 0`: this prints why and exits 1 when the
step belongs to another shard, and exits 0 when this shard runs it. The steps that build what the others share (set-up steps, and in the OS job ci_trace.SHARED:
the harness, the tier-2 renders, the toolchain checks) carry no such line and run in every shard.

    python3 tools/ci_shard.py --step JOB/NAME --check     exit 0: run it (also with CI_SHARD unset, and on any error); 1: another shard's
    python3 tools/ci_shard.py table [SHARDS]              the assignment, shard by shard, with the weight each carries
    python3 tools/ci_shard.py idle JOB --base SHA                 the shards of JOB with nothing to run on this pull request, as ",2,4,"
    python3 tools/ci_shard.py selftest

The assignment is longest-weight-first onto the least_loaded shard, from tools/ci-shard-weights.json (seconds a step took in
one measured run, for a `parallel:` member its CPU seconds over 3.3; a step it does not list weighs 3), deterministic in the checkout, so every shard
computes the same table from the same commit. `idle` asks each step's own ci_when gate exactly as the step would (ci_when.decide), so
the changes job can skip a shard's checkout and set-up; a shared step that would run keeps shard 1 busy, and any error prints
nothing, so every shard runs. A step the table does not know runs (fails closed): a renamed or new step
is run by every shard until the weights are refreshed, never by none. `selftest` and the register check (ci_changes.py check)
fail when a step carrying the line is assigned to no shard.
"""
import argparse
import functools
import json
import os
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_trace  # noqa: E402
import ci_workflow  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
WEIGHTS = ROOT / "tools" / "ci-shard-weights.json"
JOBS = ("validate", "os-e2e", "logic")
MARK = "ci_shard.py"
DEFAULT_WEIGHT = 3
SITE_STEP = "The LumiLang documentation site"
MAKE_LANE = ("Probe console steps", "Probe records against the golden records", "Detect my board end to end on the host probe")   # all make into probe/test/host/build
RECORDS_LANE = ("The records build the records drivers share is compiled once", "What an expression compiles to, with LVGL faked away",
                "A state change, a repeat and a text field behave as written on the records build",
                "The control channel scrolls a records document to an offset or a row",
                "A bound slider or arc writes its key, and every reader follows in the frame",
                "Every case of the value corpus reads as the corpus says", "A value string draws its text and its expressions on the records build",
                "A component instance's scope is the one it is written out in", "A document reads the global state it declares, and nothing else moves it",
                "A shapes group is one widget and repaints per child", "A snapping scroller moves one page per swipe",
                "What a built widget carries on the records build")   # one lumilang_cc cache per job
PINNED = {"os-e2e": dict.fromkeys(RECORDS_LANE, 1),
          "logic": {SITE_STEP: 1, "The lumilang-tools packages pack, and each command runs from its tarball via npx": 1,
                    "Probe records against the golden records": 1, "Probe console steps": 2, "Detect my board end to end on the host probe": 3,
                    "Drag maths": 2, "Knob sweep on every board": 2}}   # the make lane in three parts; the site's upload reads docs/dist; the knob sweep runs Drag maths' binary
FIXED = {"logic": {1: 20}}   # seconds of part-1 work outside the table: the two checked-post steps, `if: matrix.shard == 1`
EVERY_PART = {"logic": ("The derived firmware headers are written", "Install jscpd", "Node dependencies",
                        "The host tests compile through ccache when the runner has the volume (CI-12)", "The host tests' ccache hits (CI-12)",
                        "Every red step of this part is named at its end")}


def sharded_steps(workflow, job):
    """The names of the job's steps that carry the shard line, in workflow order."""
    return [step["name"] for step in ci_workflow.steps(workflow["jobs"][job]) if MARK in str(step.get("run", "")) and step.get("name")]


def assignment(names, weights, shards, pinned=None, fixed=None):
    """{step: shard number 1..shards}: the pinned steps where they are pinned, then heaviest first onto the least_loaded shard (ties to the lower number)."""
    load, out = [(fixed or {}).get(number, 0) for number in range(1, shards + 1)], {}
    for name, number in (pinned or {}).items():
        if name in names and number <= shards:
            load[number - 1] += weights.get(name, DEFAULT_WEIGHT)
            out[name] = number
    for name in sorted((step for step in names if step not in out), key=lambda step: (-weights.get(step, DEFAULT_WEIGHT), step)):
        least_loaded = min(range(shards), key=lambda index: (load[index], index))
        load[least_loaded] += weights.get(name, DEFAULT_WEIGHT)
        out[name] = least_loaded + 1
    return out


def load_weights(job):
    return json.loads(WEIGHTS.read_text()).get(job, {}) if WEIGHTS.exists() else {}


@functools.lru_cache(maxsize=None)
def job_assignment(job, shards):
    """{step: shard} of one job's steps that carry the line; read from build.yml once per process."""
    return assignment(sharded_steps(ci_workflow.load(ROOT), job), load_weights(job), shards, PINNED.get(job), FIXED.get(job))


def shard_of(step, shards):
    """The shard that runs `step`, or None when the table does not know it (every shard then runs it)."""
    job, _, name = step.partition("/")
    if job not in JOBS:
        return None
    return job_assignment(job, shards).get(name)


def mine(step, selector):
    """(True, why) when the shard `selector` ("i/N") runs `step`."""
    index, _, count = selector.partition("/")
    if not (index.isdigit() and count.isdigit() and 1 <= int(index) <= int(count)):
        return True, f"CI_SHARD={selector!r} is not i/N: every step runs"
    owner = shard_of(step, int(count))
    if owner is None or owner == int(index):
        return True, ""
    return False, f"this step is shard {owner}'s of {count} (this is shard {index})"


def table(shards):
    for job in JOBS:
        names = sharded_steps(ci_workflow.load(ROOT), job)
        weights = load_weights(job)
        owner = job_assignment(job, shards)
        for number in range(1, shards + 1):
            own = [name for name in names if owner[name] == number]
            print(f"{job} shard {number}: {FIXED.get(job, {}).get(number, 0) + sum(weights.get(name, DEFAULT_WEIGHT) for name in own)} s of weight, {len(own)} steps")
            for name in own:
                print(f"    {weights.get(name, DEFAULT_WEIGHT):4d}  {name}")
    return 0


def step_runs(step, base):
    """False only when the step cannot run on a pull request (`if:` says so) or its one gate, ci_when.py at the top of its
    script deciding the whole step, says on this diff that it need not; a step with no such gate runs."""
    import ci_verdict
    import ci_when
    if "github.event_name != 'pull_request'" in str(step.get("if", "")):
        return False
    line = ci_verdict.gate_line(str(step.get("run", "")))
    parsed = ci_verdict.gate_words(line) if line else None
    if parsed is None or not parsed[1]:
        return True
    words = [base if word in ("$CI_PR_BASE", "${CI_PR_BASE}") else word for word in parsed[0]]
    options = None if any("$" in word for word in words) else ci_when.parse(words + ["--", "--check"])
    return options is None or not ci_when.decide(options[0], True)


def idle(job, base):
    """The shard numbers of `job` none of whose steps would run on this diff; shard 1 also holds the shared steps."""
    workflow = ci_workflow.load(ROOT)
    found = workflow["jobs"][job]
    shards = len(found["strategy"]["matrix"]["shard"])
    owner, busy = job_assignment(job, shards), set()
    for step in ci_workflow.steps(found):
        run, name = str(step.get("run", "")), step.get("name")
        if name and (MARK in run or "tools/ci_when.py" in run) and step_runs(step, base):
            busy.add(owner.get(name, 0) if MARK in run else 1)
    return [] if 0 in busy else [number for number in range(1, shards + 1) if number not in busy]


class Checks:
    """The selftest's ledger: each call prints one line and a failure stays failed."""
    def __init__(self):
        self.ok = True

    def __call__(self, label, good):
        self.ok &= bool(good)
        print(("ok   " if good else "FAIL ") + label)


def selftest_assignment(check):
    names = [f"s{count}" for count in range(8)]
    weights = {"s0": 100, "s1": 90, "s2": 50, "s3": 40, "s4": 30, "s5": 20, "s6": 10, "s7": 1}
    got = assignment(names, weights, 3)
    check("every step is assigned to exactly one of the shards", sorted(got) == sorted(names) and set(got.values()) <= {1, 2, 3})
    check("the heaviest steps go to different shards", len({got["s0"], got["s1"], got["s2"]}) == 3)
    loads = [sum(weights[name] for name in names if got[name] == number) for number in (1, 2, 3)]
    check("no shard carries more than the heaviest step over the least_loaded", max(loads) - min(loads) <= max(weights.values()))
    check("the assignment is the same on a second computation", got == assignment(list(reversed(names)), weights, 3))
    check("a bad CI_SHARD runs every step", mine("os-e2e/x", "banana")[0] and mine("os-e2e/x", "9/3")[0])


def selftest_error(check):
    real_load, saved = ci_workflow.load, os.environ.get("CI_SHARD")

    def unreadable(*args, **kwargs):
        raise ValueError("unreadable")
    ci_workflow.load, os.environ["CI_SHARD"] = unreadable, "2/3"
    job_assignment.cache_clear()
    try:
        check("an error while asking which shard runs a step runs it, never skips it", main(["--step", "validate/x", "--check"]) == 0)
    finally:
        ci_workflow.load = real_load
        job_assignment.cache_clear()
        if saved is None:
            os.environ.pop("CI_SHARD", None)
        else:
            os.environ["CI_SHARD"] = saved
    check("another job's step is never held back", mine("lvglcmp/x", "1/4")[0])


def selftest_workflow(check):
    workflow = ci_workflow.load(ROOT)
    for job in JOBS:
        steps = sharded_steps(workflow, job)
        owner = job_assignment(job, 3)
        check(f"{job} has steps that carry the shard line", len(steps) > 10)
        check(f"every {job} step carrying the line runs in exactly one of 3 shards",
              all(sum(mine(f"{job}/{name}", f"{number}/3")[0] for number in range(1, 4)) == 1 for name in steps) and set(owner) == set(steps))
        check(f"no {job} step carrying the line is a shared build step (it must run in every shard)",
              not set(steps) & (set(ci_trace.SHARED) | set(EVERY_PART.get(job, ()))))
        check(f"the {job} weights name only steps that exist", set(load_weights(job)) <= {step.get("name") for step in ci_workflow.steps(workflow["jobs"][job])})
        check(f"every {job} pin names a step that carries the line", set(PINNED.get(job, {})) <= set(steps))
        literals = {step["name"]: re.search(r"ci_shard\.py --step (['\"])(.*?)\1 --check", step["run"]) for step in ci_workflow.steps(workflow["jobs"][job])
                    if step.get("name") in set(steps)}
        check(f"the step each {job} line asks about is the step that carries it", all(found and found[2] == f"{job}/{name}" for name, found in literals.items()))
    selftest_every_part(check, workflow)


def selftest_every_part(check, workflow):
    """The logic job: a named run step without the line is one every part runs, and each `matrix.shard == N` is a shard the table fills."""
    job = "logic"
    steps = ci_workflow.steps(workflow["jobs"][job])
    unsharded = {step["name"] for step in steps if "run" in step and step.get("name") and MARK not in step["run"]}
    check(f"a {job} step without the shard line is one every part must run", unsharded == set(EVERY_PART[job]))
    check(f"each {job} step that runs another's output runs in that step's part (ci_trace.LOGIC_PAIRS)",
          all(job_assignment(job, 3).get(consumer) == job_assignment(job, 3).get(producer) is not None for consumer, producer in ci_trace.LOGIC_PAIRS))
    check(f"the steps that make into probe/test/host/build run in {len(MAKE_LANE)} different parts", len({job_assignment(job, 3)[name] for name in MAKE_LANE}) == len(MAKE_LANE))
    named = {int(number) for step in steps for number in re.findall(r"matrix\.shard == (\d+)", str(step.get("if", "")))}
    check(f"the {job} steps that `if: matrix.shard == N` name the shards its fixed work and its site build sit on",
          named == set(FIXED[job]) | {PINNED[job][SITE_STEP]})
    check(f"the {job} site is uploaded by the shard that builds it", any(
        step.get("name") == "The documentation site, as it will be served" and f"matrix.shard == {PINNED[job][SITE_STEP]}" in str(step.get("if"))
        for step in steps))


def selftest_idle(check):
    """idle: on an empty diff every gated step skips, so a shard holding only gated steps is idle; each step's answer is the one
    ci_when.py gives that step's own gate line; an unreadable base keeps every shard."""
    import ci_verdict
    import subprocess
    found = subprocess.run(["git", "rev-parse", "HEAD"], capture_output=True, text=True, cwd=ROOT)
    check("the selftest reads this checkout's HEAD", found.returncode == 0)
    head = found.stdout.strip()
    workflow = ci_workflow.load(ROOT)
    steps = [step for step in ci_workflow.steps(workflow["jobs"]["os-e2e"]) if MARK in str(step.get("run", "")) and ci_verdict.gate_line(step["run"])]
    sample = steps[:: max(1, len(steps) // 6)]
    for step in sample:
        words = ci_verdict.gate_words(ci_verdict.gate_line(step["run"]))[0]
        alone = subprocess.run([sys.executable, str(ROOT / "tools/ci_when.py"), *[head if word == "$CI_PR_BASE" else word for word in words], "--check"],
                               capture_output=True, text=True, cwd=ROOT).returncode
        check(f"idle asks {step['name'][:50]} as its own gate does", step_runs(step, head) == (alone == 0))
    shards = idle("os-e2e", head)
    gated = {job_assignment("os-e2e", 5)[step["name"]] for step in ci_workflow.steps(workflow["jobs"]["os-e2e"])
             if MARK in str(step.get("run", "")) and step_runs(step, head)}
    check("on an empty diff the idle shards are the ones whose every step its gate skips", set(shards) == set(range(2, 6)) - gated)
    check("an unreadable base keeps every shard", idle("os-e2e", "0" * 40) == [])
    quoted = ci_verdict.gate_words("""python3 tools/ci_when.py --step "os-e2e/a || b" --traced --check || exit 0""")
    check("a gate whose step name holds || is still one gate", quoted == (["--step", "os-e2e/a || b", "--traced"], True))


def selftest():
    check = Checks()
    selftest_assignment(check)
    selftest_error(check)
    selftest_workflow(check)
    selftest_idle(check)
    print("ci_shard selftest: " + ("ok" if check.ok else "failed"))
    return 0 if check.ok else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", nargs="?", choices=["table", "selftest", "idle"])
    parser.add_argument("count", nargs="?", default="4")
    parser.add_argument("--step", default="")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--base", default="")
    args = parser.parse_args(argv)
    if args.command == "selftest":
        return selftest()
    if args.command == "idle":
        found = idle(args.count, args.base) if args.base else []   # no base (a push): every shard runs
        print("," + "".join(f"{number}," for number in found) if found else "")
        return 0
    if args.command == "table":
        return table(int(args.count))
    if not (args.step and args.check):
        print(__doc__)
        return 2
    try:
        runs, why = mine(args.step, os.environ.get("CI_SHARD", ""))
    except Exception as error:  # an error is no answer: the step runs, as ci_when.py --check does, since `|| exit 0` reads 1 as a skip
        print(f"ci_shard: could not tell which shard runs this step, so this shard runs it: {error}")
        return 0
    if not runs:
        print(f"skipped: {why}")
    return 0 if runs else 1


if __name__ == "__main__":
    sys.exit(main())
