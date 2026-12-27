#!/usr/bin/env python3
"""Only build.yml's publishing job reads the signing keys, only for main, in the environment that holds them. @req CI-58

    python3 tools/test_release_key_scope.py           check this tree's workflows, then show each way around is caught
    python3 tools/test_release_key_scope.py --help    this text

A build signs with a key it makes for its own run, and one that got none stops: the lines that open the step are run here,
with an openssl that makes a key and one that fails.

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

KEYS = {"OTA_SIGNING_KEY", "OTA_DEV_SIGNING_KEY"}   # the release key and the dev channel's
HOLDER = ("build.yml", "pages")
ENVIRONMENT = "release"
MAIN_ONLY = "github.ref == 'refs/heads/main'"
DEVELOPMENT = "lumilang/lumilang-firmware-next"
KEY_STEP = "release_key"
KEY_PRESENT = "${{ secrets.OTA_SIGNING_KEY != '' }}"
MAY_FAIL = ("libpub", "examplespub")    # publishes beside the page, which is out already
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
    for key in sorted(KEYS & read) if not holder else ():
        yield f"{where} reads {key}; only {HOLDER[0]} job {HOLDER[1]} may"
    named = str(environment_name(job) or "")
    if not holder and (named.lower() == ENVIRONMENT or "${{" in named):
        yield f"{where} names the environment `{named}`, which would hand it the release secrets"


def holder_problems(job):
    where = f"{HOLDER[0]} job {HOLDER[1]}"
    if job is None:
        return   # this repository publishes no release (its pages job is left out): no job may read the key, which problems() holds
    if environment_name(job) != ENVIRONMENT:
        yield f"{where} does not name the environment `{ENVIRONMENT}`"
    if MAIN_ONLY not in top_level_terms(str(job.get("if", ""))):
        yield f"{where} can run for a ref other than main"


def problems(workflows):
    """What lets something other than the publishing job at the release key; `workflows` is {file name: parsed}."""
    found = []
    for file_name, workflow in sorted(workflows.items()):
        if secrets_read({name: value for name, value in workflow.items() if name != "jobs"}) & {*KEYS, None}:
            found.append(f"{file_name}: a workflow-level value reads a signing key or every secret")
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
    yield "a build step reads the dev channel's key", changed(
        lambda jobs, _: jobs["panel"]["steps"].append({"run": "true", "env": {"K": "${{ secrets.OTA_DEV_SIGNING_KEY }}"}}))
    yield "a job added later reads it", changed(lambda jobs, _: jobs.update(added={"steps": [step]}))
    yield "another workflow reads it, spelled by index", changed(
        lambda _, every: every.update({"other.yml": {"jobs": {"a": {"env": {"K": "${{ secrets['ota_signing_key'] }}"}}}}}))
    yield "a job passes every secret as JSON", changed(lambda jobs, _: jobs["panel"].update(env={"S": "${{ toJSON(secrets) }}"}))
    yield "a called workflow inherits the secrets", changed(lambda jobs, _: jobs.update(called={"uses": "./x.yml", "secrets": "inherit"}))
    if "pages" not in workflows["build.yml"]["jobs"]:
        return
    yield "the publishing job leaves the environment", changed(lambda jobs, _: jobs["pages"].pop("environment", None))
    yield "the publishing job may run off main", changed(
        lambda jobs, _: jobs["pages"].update({"if": "${{ github.ref == 'refs/heads/main' || github.event_name == 'push' }}"}))
    yield "another job takes the environment", changed(lambda jobs, _: jobs["panel"].update(environment={"name": "release"}))


MADE = "openssl genrsa"


def pages_problems(pages):
    """keyless_problems of the publishing job; none where this repository has no publishing job."""
    return list(keyless_problems(pages)) if pages else []


def pages_not_caught(pages):
    """The ways around the publishing job's key step that keyless_problems misses; none without that job."""
    return [name for name, changed in keyless_ways_around(pages) if not list(keyless_problems(changed))] if pages else []


def unsigned_problems(workflow):
    """The panel builds of the workflow that make no signing key, or would build unsigned when making it fails."""
    builds = [step for job in workflow["jobs"].values() for step in job.get("steps", []) if re.search(r"plugc\.py .*--name ship\b", step.get("run", ""))]
    if not builds:
        yield "no step of build.yml builds the shipped set: this check reads nothing"
    for step in builds:
        lines = step["run"].splitlines()
        exported = next((number for number, line in enumerate(lines) if "export PANEL_OTA_KEY" in line), None)
        if exported is None or MADE not in "\n".join(lines[:exported]):
            yield f"step {step['name']!r} makes and exports no signing key: its images would be unsigned"
            continue
        guard = "\n".join(lines[:exported + 1])
        for made, openssl in ((True, "openssl() { echo a key; }"), (False, "openssl() { return 1; }")):
            ran = subprocess.run(["bash", "-c", f"{openssl}\n{guard}"], env={"PATH": "/usr/bin:/bin"}, capture_output=True)
            if (ran.returncode == 0) != made:
                yield f"step {step['name']!r}: with {'a' if made else 'no'} key made it {'stops' if made else 'goes on unsigned'}"


def waits_for(condition, known):
    """Whether a step's condition needs the key's presence, or the result of a step in `known`, which does."""
    terms = top_level_terms(condition)
    return f"steps.{KEY_STEP}.outputs.present == 'true'" in terms or any(
        re.fullmatch(rf"steps\.{name}\.(outputs\.\w+ == 'true'|outcome == 'success')", term) for name in known for term in terms)


def key_step_problems(step):
    """Where the key step's script does other than: go on with the key, warn without it in development, fail without it elsewhere."""
    for present, repository, passes in (("true", DEVELOPMENT, True), ("true", "lumilang/other", True), ("false", DEVELOPMENT, True),
                                        ("false", "lumilang/other", False)):
        ran = subprocess.run(["bash", "-e", "-c", step["run"]], capture_output=True, text=True,
                             env={"PRESENT": present, "GITHUB_REPOSITORY": repository, "GITHUB_OUTPUT": "/dev/stdout",
                                  "GITHUB_STEP_SUMMARY": "/dev/null", "PATH": "/usr/bin:/bin"})
        if (ran.returncode == 0) != passes or f"present={present}" not in ran.stdout or ("::warning" in ran.stdout) != (present == "false" and passes):
            yield f"key {present}, {repository}: exit {ran.returncode}, {ran.stdout!r}"


def later_step_problems(steps):
    """The steps that may fail unseen, run after a failed step, or, after the key step, run without the key."""
    skipped = set()   # steps that run only with the key; not the key step itself, which succeeds without it too
    for number, step in enumerate(steps):
        name, condition = step.get("name") or step.get("uses") or step.get("run"), str(step.get("if", ""))
        if "continue-on-error" in step and step.get("id") not in MAY_FAIL:
            yield f"step {name!r} may fail unseen"
        if re.search(r"\b(always|cancelled|failure|success)\s*\(", condition):
            yield f"step {name!r} can run after a failed step"
        if number > 1 and not waits_for(condition, skipped):
            yield f"step {name!r} runs without the release key"
        elif number > 1:
            skipped.add(step.get("id"))


def keyless_problems(job):
    """What the publishing job could do without the release key or after a failed step, and where a missing key would not fail it."""
    steps = job["steps"]
    if "needs.probe.result" not in str(steps[0]) or "if" in steps[0] or steps[1].get("id") != KEY_STEP:
        yield f"the publishing job does not open with the needed jobs' results and then the step `{KEY_STEP}`"
        return
    if steps[1].get("env") != {"PRESENT": KEY_PRESENT} or "if" in steps[1]:
        yield f"step `{KEY_STEP}` does not always ask whether OTA_SIGNING_KEY is there"
    if "continue-on-error" in job:
        yield "the publishing job may go on after an error"
    yield from key_step_problems(steps[1])
    yield from later_step_problems(steps)


def keyless_ways_around(job):
    """(name, publishing job changed that way): each must be refused by keyless_problems."""
    def changed(change):
        copied = copy.deepcopy(job)
        change({step.get("id") or step.get("name") or step.get("uses"): step for step in copied["steps"]}, copied)
        return copied
    for value in ("true", "${{ secrets.OTA_SIGNING_KEY == '' }}", "${{ secrets.OTA_DEV_SIGNING_KEY != '' }}"):
        yield f"the key's presence is {value}", changed(lambda steps, _, value=value: steps[KEY_STEP].update(env={"PRESENT": value}))
    yield "the key step is skipped", changed(lambda steps, _: steps[KEY_STEP].update({"if": "false"}))
    yield "the key step may fail", changed(lambda steps, _: steps[KEY_STEP].update({"continue-on-error": True}))
    yield "signing may fail", changed(lambda steps, _: steps["Sign the release copies"].update({"continue-on-error": True}))
    yield "the job may fail", changed(lambda _, whole: whole.update({"continue-on-error": True}))
    for function in ("always()", "!cancelled()"):
        yield f"publishing under {function}", changed(
            lambda steps, _, function=function: steps["publish"].update({"if": f"{function} && {steps['publish']['if']}"}))
    yield "publishing without a condition", changed(lambda steps, _: steps["publish"].pop("if"))
    yield "publishing on another ground too", changed(lambda steps, _: steps["publish"].update({"if": f"{steps['publish']['if']} || true"}))
    yield "publishing once the key step succeeded", changed(
        lambda steps, _: steps["publish"].update({"if": f"steps.{KEY_STEP}.outcome == 'success'"}))
    yield "the needed jobs' results are skipped", changed(lambda _, whole: whole["steps"][0].update({"if": "false"}))
    yield "a step before the key step", changed(lambda _, whole: whole["steps"].insert(1, {"run": "true"}))


def main():
    if "--help" in sys.argv[1:]:
        print(__doc__)
        return 0
    workflows = {path.name: ci_workflow.parse(path.read_text())
                 for path in sorted((ROOT / ".github/workflows").glob("*.y*ml"))}
    pages = workflows["build.yml"]["jobs"].get("pages")   # absent where no release is published from this repository
    found = [*problems(workflows), *unsigned_problems(workflows["build.yml"]), *pages_problems(pages)]
    for problem in found:
        print(f"FAIL: {problem}")
    if found:
        return 1
    passed = [name for name, changed in ways_around(workflows) if not problems(changed)]
    passed += pages_not_caught(pages)
    for name in passed:
        print(f"FAIL: not caught: {name}")
    unsigned = copy.deepcopy(workflows["build.yml"])
    for step in unsigned["jobs"]["panel"]["steps"]:
        step["run"] = step.get("run", "").replace('[ -n "$PANEL_OTA_KEY" ] ||', "true ||")
    if not list(unsigned_problems(unsigned)):
        passed.append("a build whose key could not be made goes on")
        print("FAIL: not caught: a build whose key could not be made goes on")
    print(f"release key scope: {len(workflows)} workflows, {'FAIL' if passed else 'ok'}")
    return 1 if passed else 0


if __name__ == "__main__":
    sys.exit(main())
