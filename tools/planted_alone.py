#!/usr/bin/env python3
"""planted_alone - no `parallel:` step of build.yml edits the checkout that its neighbours read. @req WEB-111

    python3 tools/planted_alone.py check       exits 1 on a parallel step that plants a fault or a repair in the checkout
    python3 tools/planted_alone.py selftest

A step that compiles the edited file meanwhile fails on a fault nobody made. Known by their commands: the flashing page's
planted faults and proved repairs, and the redcheck_ tools that edit in place; the others work on a copy. A new tool that
edits in place, and a script that wraps one of these, are not seen.
"""
import re
import sys

import ci_workflow

EDITS_THE_CHECKOUT = re.compile(r"\bmutants\.js\b|\bjourneys\.py mutants\b|\b(?:held\.js|journeys\.py held)\b[^;&|]*--prove\b"
                                r"|\bredcheck_(?:confirm_classes|lumilang_scope|records|store_install)\.py\b")


def planted_beside(document):
    """Each member of a `parallel:` block that edits the checkout."""
    return [f"{job_id}/{ci_workflow.step_key(step)}: edits the checkout beside the steps of its `parallel:` block; make it a step of its own"
            for job_id, job in (document.get("jobs") or {}).items() for block in ci_workflow.blocks(job) for step in block.get("parallel", [])
            if EDITS_THE_CHECKOUT.search(" ".join(str(step.get("run", "")).replace("\\\n", " ").split()))]


def selftest():
    edits = ("node some/mutants.js --only x", "cd some && node mutants.js", "python3 journeys.py  mutants", "python3 journeys.py \\\n  mutants",
             "python3 journeys.py held --only x --prove", "node held.js --prove", "python3 redcheck_records.py")
    reads = ("python3 journeys.py held", "node held.js --selftest", "python3 journeys.py run; other --prove", "python3 redcheck_outputs.py", "true")
    failures = []
    for command in (*edits, *reads):
        step = {"name": "planted", "run": command}
        beside = planted_beside({"jobs": {"a": {"steps": [{"parallel": [step, {"name": "neighbour", "run": "true"}]}]}}})
        if len(beside) != (command in edits):
            failures.append(f"{command!r} in a parallel block: {beside}")
        if planted_beside({"jobs": {"a": {"steps": [step]}}}):
            failures.append(f"{command!r} in a step of its own is refused")
    print("planted_alone selftest:", "; ".join(failures) or "ok")
    return 1 if failures else 0


def main():
    if sys.argv[1:] == ["selftest"]:
        return selftest()
    if sys.argv[1:] != ["check"]:
        print(__doc__)
        return 0 if sys.argv[1:] in (["--help"], ["-h"]) else 2
    found = planted_beside(ci_workflow.load(ci_workflow.ROOT))
    print("\n".join(found) or "planted_alone: no parallel step edits the checkout")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
