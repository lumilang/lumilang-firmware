#!/usr/bin/env python3
"""ci_shard - which shard of a split job runs a step. @req CI-23

A job that is too long for the 4-minute budget runs as N jobs side by side (build.yml `shard` matrix, CI_SHARD=i/N): today
`validate` ("lumilang documents", three parts). Every step that does sharded work starts with `python3 tools/ci_shard.py --step JOB/NAME --check || exit 0`: this prints why and exits 1 when the
step belongs to another shard, and exits 0 when this shard runs it. The steps that build what the others share (set-up steps, and in the OS job ci_trace.SHARED:
the harness, the tier-2 renders, the toolchain checks) carry no such line and run in every shard.

    python3 tools/ci_shard.py --step JOB/NAME --check     exit 0: run it (also with CI_SHARD unset, and on any error); 1: another shard's
    python3 tools/ci_shard.py table [SHARDS]              the assignment, shard by shard, with the weight each carries
    python3 tools/ci_shard.py selftest

The assignment is longest-weight-first onto the least_loaded shard, from tools/ci-shard-weights.json (seconds a step took in
one measured run; a step it does not list weighs its declared `cost_s`, else 3), deterministic in the checkout, so every shard
computes the same table from the same commit. A step the table does not know runs (fails closed): a renamed or new step
is run by every shard until the weights are refreshed, never by none. `selftest` and the register check (ci_changes.py check)
fail when a step carrying the line is assigned to no shard.
"""
import argparse
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_trace  # noqa: E402
import ci_workflow  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
WEIGHTS = ROOT / "tools" / "ci-shard-weights.json"
JOBS = ("validate", "os-e2e")
MARK = "ci_shard.py"
DEFAULT_WEIGHT = 3


def sharded_steps(workflow, job):
    """The names of the job's steps that carry the shard line, in workflow order."""
    return [step["name"] for step in ci_workflow.steps(workflow["jobs"][job]) if MARK in str(step.get("run", "")) and step.get("name")]


def assignment(names, weights, shards):
    """{step: shard number 1..shards}: heaviest first onto the least_loaded shard (ties to the lower number)."""
    load, out = [0] * shards, {}
    for name in sorted(names, key=lambda step: (-weights.get(step, DEFAULT_WEIGHT), step)):
        least_loaded = min(range(shards), key=lambda index: (load[index], index))
        load[least_loaded] += weights.get(name, DEFAULT_WEIGHT)
        out[name] = least_loaded + 1
    return out


def load_weights(job):
    return json.loads(WEIGHTS.read_text()).get(job, {}) if WEIGHTS.exists() else {}


def shard_of(step, shards):
    """The shard that runs `step`, or None when the table does not know it (every shard then runs it)."""
    job, _, name = step.partition("/")
    if job not in JOBS:
        return None
    return assignment(sharded_steps(ci_workflow.load(ROOT), job), load_weights(job), shards).get(name)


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
        owner = assignment(names, weights, shards)
        for number in range(1, shards + 1):
            own = [name for name in names if owner[name] == number]
            print(f"{job} shard {number}: {sum(weights.get(name, DEFAULT_WEIGHT) for name in own)} s of weight, {len(own)} steps")
            for name in own:
                print(f"    {weights.get(name, DEFAULT_WEIGHT):4d}  {name}")
    return 0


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
    try:
        check("an error while asking which shard runs a step runs it, never skips it", main(["--step", "validate/x", "--check"]) == 0)
    finally:
        ci_workflow.load = real_load
        if saved is None:
            os.environ.pop("CI_SHARD", None)
        else:
            os.environ["CI_SHARD"] = saved
    check("another job's step is never held back", mine("lvglcmp/x", "1/4")[0])


def selftest_workflow(check):
    workflow = ci_workflow.load(ROOT)
    for job in JOBS:
        steps = sharded_steps(workflow, job)
        owner = assignment(steps, load_weights(job), 3)
        check(f"{job} has steps that carry the shard line", len(steps) > 10)
        check(f"every {job} step carrying the line runs in exactly one of 3 shards",
              all(sum(mine(f"{job}/{name}", f"{number}/3")[0] for number in range(1, 4)) == 1 for name in steps) and set(owner) == set(steps))
        check(f"no {job} step carrying the line is a shared build step (it must run in every shard)", not set(steps) & set(ci_trace.SHARED))
        check(f"the {job} weights name only steps that exist", set(load_weights(job)) <= {step.get("name") for step in ci_workflow.steps(workflow["jobs"][job])})


def selftest():
    check = Checks()
    selftest_assignment(check)
    selftest_error(check)
    selftest_workflow(check)
    print("ci_shard selftest: " + ("ok" if check.ok else "failed"))
    return 0 if check.ok else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", nargs="?", choices=["table", "selftest"])
    parser.add_argument("count", nargs="?", type=int, default=4)
    parser.add_argument("--step", default="")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args(argv)
    if args.command == "selftest":
        return selftest()
    if args.command == "table":
        return table(args.count)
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
