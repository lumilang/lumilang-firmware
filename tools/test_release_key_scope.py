#!/usr/bin/env python3
"""Only build.yml's publishing job reads the release signing key, only for main, in the environment that holds it. @req CI-58

    python3 tools/test_release_key_scope.py           check this tree's workflows, then show each way around is caught
    python3 tools/test_release_key_scope.py --help    this text

A build with no dev key stops too: the guard that opens each step signing with it is run here, with and without a key.

It reads the workflow files; the environment's branch rule and where the secret is stored are repository settings.
"""
import copy
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import ci_workflow  # noqa: E402

KEY = "OTA_SIGNING_KEY"
HOLDER = ("build.yml", "pages")
ENVIRONMENT = "release"
MAIN_ONLY = "github.ref == 'refs/heads/main'"
SECRETS_CONTEXT = re.compile(r"\bsecrets\b(?:\s*\.\s*([A-Za-z_]\w*)|\s*\[\s*'([A-Za-z_]\w*)'\s*\])?", re.IGNORECASE)


def expressions(node, name=None):
    """Every expression under a workflow node: each `${{ }}`, and an `if:` as a whole."""
    if isinstance(node, dict):
        for child_name, child in node.items():
            yield from expressions(child, child_name)
    elif isinstance(node, list):
        for child in node:
            yield from expressions(child)
    elif isinstance(node, str):
        yield from [node] if name == "if" and "${{" not in node else re.findall(r"\$\{\{(.*?)\}\}", node, re.DOTALL)


def secrets_read(node):
    """The upper-cased secret names a node reads; None stands for the whole context."""
    return {(found.group(1) or found.group(2) or "").upper() or None
            for expression in expressions(node) for found in SECRETS_CONTEXT.finditer(expression)}


def top_level_terms(condition):
    """The `&&` operands of a condition, or none when an `||` outside parentheses can skip them."""
    text = re.sub(r"^\s*\$\{\{|\}\}\s*$", "", condition)
    depth, terms, start = 0, [], 0
    for position, character in enumerate(text):
        depth += {"(": 1, ")": -1}.get(character, 0)
        if depth == 0 and text.startswith("||", position):
            return []
        if depth == 0 and text.startswith("&&", position):
            terms.append(text[start:position])
            start = position + 2
    return [term.strip() for term in [*terms, text[start:]]]


def environment_name(job):
    named = job.get("environment")
    return named.get("name") if isinstance(named, dict) else named


def job_problems(file_name, job_id, job):
    where, holder = f"{file_name} job {job_id}", (file_name, job_id) == HOLDER
    read = secrets_read(job)
    if None in read or "secrets" in job:
        yield f"{where} hands on the whole secrets context"
    if KEY in read and not holder:
        yield f"{where} reads {KEY}; only {HOLDER[0]} job {HOLDER[1]} may"
    named = str(environment_name(job) or "")
    if not holder and (named.lower() == ENVIRONMENT or "${{" in named):
        yield f"{where} names the environment `{named}`, which would hand it the release secrets"


def holder_problems(job):
    where = f"{HOLDER[0]} job {HOLDER[1]}"
    if job is None:
        yield f"{where} does not exist"
        return
    if environment_name(job) != ENVIRONMENT:
        yield f"{where} does not name the environment `{ENVIRONMENT}`"
    if MAIN_ONLY not in top_level_terms(str(job.get("if", ""))):
        yield f"{where} can run for a ref other than main"


def problems(workflows):
    """What lets something other than the publishing job at the release key; `workflows` is {file name: parsed}."""
    found = []
    for file_name, workflow in sorted(workflows.items()):
        if secrets_read({name: value for name, value in workflow.items() if name != "jobs"}) & {KEY, None}:
            found.append(f"{file_name}: a workflow-level value reads the release key or every secret")
        for job_id, job in (workflow.get("jobs") or {}).items():
            found += job_problems(file_name, job_id, job)
    return found + list(holder_problems((workflows.get(HOLDER[0], {}).get("jobs") or {}).get(HOLDER[1])))


def ways_around(workflows):
    """(name, workflows changed that way): each must be refused."""
    def changed(change):
        copied = copy.deepcopy(workflows)
        change(copied["build.yml"]["jobs"], copied)
        return copied
    step = {"run": "true", "env": {"K": "${{ secrets.OTA_SIGNING_KEY }}"}}
    yield "a build step reads the key", changed(lambda jobs, _: jobs["panel"]["steps"].append(step))
    yield "a job added later reads it", changed(lambda jobs, _: jobs.update(added={"steps": [step]}))
    yield "another workflow reads it, spelled by index", changed(
        lambda _, every: every.update({"other.yml": {"jobs": {"a": {"env": {"K": "${{ secrets['ota_signing_key'] }}"}}}}}))
    yield "a job passes every secret as JSON", changed(lambda jobs, _: jobs["panel"].update(env={"S": "${{ toJSON(secrets) }}"}))
    yield "a called workflow inherits the secrets", changed(lambda jobs, _: jobs.update(called={"uses": "./x.yml", "secrets": "inherit"}))
    yield "the publishing job leaves the environment", changed(lambda jobs, _: jobs["pages"].pop("environment", None))
    yield "the publishing job may run off main", changed(
        lambda jobs, _: jobs["pages"].update({"if": "${{ github.ref == 'refs/heads/main' || github.event_name == 'push' }}"}))
    yield "another job takes the environment", changed(lambda jobs, _: jobs["panel"].update(environment={"name": "release"}))


def unsigned_problems(workflow):
    """The steps that take the dev key as PANEL_OTA_KEY and would build unsigned without it, or refuse a fork, which gets no secret."""
    signing = [step for job in workflow["jobs"].values() for step in job.get("steps", []) if "DEV" in step.get("env", {}).get("PANEL_OTA_KEY", "")]
    if not signing:
        yield "no step of build.yml signs with the dev key: this check reads nothing"
    for step in signing:
        lines = step["run"].splitlines()
        last = next((number for number, line in enumerate(lines) if '"$PANEL_OTA_KEY"' in line), 0)
        guard = "\n".join(lines[:last + 1])
        for key, fork, builds in (("", "false", False), ("", "true", True), ("a key", "false", True)):
            ran = subprocess.run(["bash", "-c", guard], env={"PANEL_OTA_KEY": key, "FORK": fork, "PATH": "/usr/bin:/bin"}, capture_output=True)
            if (ran.returncode == 0) != builds:
                yield f"step {step['name']!r}: key {'set' if key else 'missing'}, fork {fork}: it {'stops' if builds else 'goes on unsigned'}"


def main():
    if "--help" in sys.argv[1:]:
        print(__doc__)
        return 0
    workflows = {path.name: ci_workflow.parse(path.read_text())
                 for path in sorted((ROOT / ".github/workflows").glob("*.y*ml"))}
    found = [*problems(workflows), *unsigned_problems(workflows["build.yml"])]
    for problem in found:
        print(f"FAIL: {problem}")
    if found:
        return 1
    passed = [name for name, changed in ways_around(workflows) if not problems(changed)]
    for name in passed:
        print(f"FAIL: not caught: {name}")
    print(f"release key scope: {len(workflows)} workflows, {'FAIL' if passed else 'ok'}")
    return 1 if passed else 0


if __name__ == "__main__":
    sys.exit(main())
