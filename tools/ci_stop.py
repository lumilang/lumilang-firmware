#!/usr/bin/env python3
"""ci_stop - what CI does once something is red: a pull request's heavy jobs stop at its first red required step, and each gate job names its red steps.

    python3 tools/ci_stop.py red       the last step of the RUN_ALL jobs: one ::error:: line per red step of this job, exit 1
    python3 tools/ci_stop.py await JOB a required job's step: waits for this run's job named JOB (its newest attempt), exit 1 unless
                                       it passed (`panel app (esp32s3)` awaits panel-kernels)
    python3 tools/ci_stop.py check     exit 1 naming each step that breaks a rule below
    python3 tools/ci_stop.py selftest

No heavy job waits for logic or validate: each WATCHED job starts tools/ci_stop_watch.py (the stop, its rule in its docstring)
through STOP_ACTION, whose step is skipped on the pull request whose head branch is EXEMPT_BRANCH, so that one runs every step.

GitHub skips a step whose `if:` names no status function once an earlier step failed, so in the RUN_ALL
jobs every step but the gate names one (`!cancelled()` for a check; in the panel and lvglcmp jobs only the steps after
their setup, SETUP_UNTIL), and the last step runs `red` under `failure()`, itself or through RED_STEPS: it reads this
run attempt's jobs (JOBS, $GH_TOKEN), takes the one on $RUNNER_NAME and names each red step;
the steps that started after a CI-9 stop are counted, not named. It exits 1 whatever it could read. In the OS jobs a
step runs at most one test (TEST) outside `tools/ci_par.py`, whose `-j 1` runs each whatever an earlier one did; every
step of build.yml has a `timeout-minutes` no longer than its job's, so a hang ends in its own step. In no run block of any
workflow or composite action can a test fail and leave its step green: a test before the last `&&` of a list that is not
the script's last, one whose `||` neither exits nor records it, a pipe stage without pipefail, a background one, one in an
`sh -c` without -e or a ci_par member, and one handed a program's output by `$( )` (`dropped`). A job that calls npm or npx, itself or in a shell script it runs, has an
earlier actions/setup-node step, as the runners' PATH holds no npm (`npm_findings`). Every actions/upload-artifact step of any
workflow or composite action names its `retention-days` and overwrites (`upload_findings`, CI-9). @req CI-49
"""
import contextlib
import datetime
import io
import os
import re
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

import ci_workflow
import ci_stop_watch
from ci_stop_watch import (GROUP, LOGIC, VALIDATE, announce, announcement, feeds_required, fetch, first_red, limited_pause, poll,
                           pull_request_verdict, verdict, victims)

# Jobs that must start the stop on a pull request: every heavy one.
# os-e2e and os-e2e-web start it through os-host-tier.
WATCHED = ("probe", "panel", "panel-kernels", "logic", "validate", "os-e2e", "os-e2e-web", "docs-editor", "owner-flows", "lvglcmp")
HOST_TIER = "./.github/actions/os-host-tier"
OS_JOBS = ("os-e2e", "os-e2e-web")
RUN_ALL = OS_JOBS + ("logic", "validate", "panel", "panel-kernels", "lvglcmp")
RED_STEPS = "./.github/actions/red-steps"
STOP_ACTION = ".github/actions/stop-on-red/action.yml"   # starts `watch`; every WATCHED job uses it
EXEMPT_BRANCH = "lv-obj-records-poc"   # its pull request runs every step, so every red shows
# Each job's last setup step: the steps up to it stop at a red one, the steps after it run whatever it said.
SETUP_UNTIL = {"panel": "Flash, internal RAM and LVGL held to their baselines", "panel-kernels": "./.github/actions/submodules",
               "lvglcmp": "The host builds go through ccache when the runner has the volume (CI-12)"}
# A command that is a test: a script named test_*, or one given `check` or `selftest`; `ci_when.py ... -- CMD` runs CMD.
TEST = re.compile(r"^(?:\[[^]]*\] *\|\| *)?(?:\w+=\S* +)*(?:python3|node|bash)(?: +-\w+)* +(\S+)(?: +(\S+))?")
STATUS = re.compile(r"\b(?:success|failure|always|cancelled)\(\)")
JOBS = "{GITHUB_API_URL}/repos/{GITHUB_REPOSITORY}/actions/runs/{GITHUB_RUN_ID}/attempts/{GITHUB_RUN_ATTEMPT}/jobs?per_page=100"
# Every job's newest attempt: a re-run of failed jobs re-runs the awaited one beside its waiter, or carries its earlier pass.
LATEST = "{GITHUB_API_URL}/repos/{GITHUB_REPOSITORY}/actions/runs/{GITHUB_RUN_ID}/jobs?filter=latest&per_page=100&page={page}"
AWAIT_PAUSE, AWAIT_FAILURES = 20, 10   # ten failed reads in a row (over 10 minutes with the back-off) end the wait, red
AWAIT_FATAL = {401, 404}   # a token or a run that will not come back: red at once


def tests(run):
    """How many test commands a `run:` script starts outside ci_par, one per line or `&&` part."""
    count = 0
    for line in str(run or "").splitlines():
        line = line.split(" #")[0].strip()
        if "ci_par.py" in line:
            continue
        for command in re.split(r"&&|;", line.split(" -- ", 1)[-1] if "ci_when.py" in line else line):
            found = TEST.match(command.strip())
            count += bool(found and (found.group(1).rsplit("/", 1)[-1].startswith("test_") or found.group(2) in ("check", "selftest")))
    return count


def run_all_findings(job_id, steps):
    """Each step a red step before it would skip or, in an OS job, that hides a red test; a last step that names none."""
    keys = [ci_workflow.step_key(step) for step in steps]
    until = SETUP_UNTIL.get(job_id)
    if until and until not in keys:
        return [f"{job_id}: no step is called {until!r}, so the steps that must run after a red one are unknown"]
    out = [f"{job_id}/{key}: its `if:` names no status function, so a red step before it skips it"
           for key, step in list(zip(keys, steps))[keys.index(until) + 1 if until else 0:]
           if step.get("id") != "gate" and step.get("if") is not False and not STATUS.search(str(step.get("if", "")))]
    out += [f"{job_id}/{ci_workflow.step_key(step)}: {tests(step.get('run'))} tests one after another, so a red one hides "
            "the rest: run them through `python3 tools/ci_par.py -j 1`" for step in steps
            if job_id in OS_JOBS and tests(step.get("run")) > 1]
    return out + ([] if ends_red(steps[-1] if steps else {}) else
                  [f"{job_id}: its last step does not run `python3 tools/ci_stop.py red` under `failure()`"])


PARK = re.compile(r"\b[Pp]ark(?:ed)? (?:the )?(?:host )?build tree")


def watched_findings(workflow):
    """Each heavy job that does not start the stop: a red required step would leave it running. @req CI-9"""
    stop = "./" + STOP_ACTION.rsplit("/", 1)[0]
    jobs = workflow.get("jobs") or {}
    return [f"{job_id}: it never starts the stop ({stop}), so a pull request's first red required step leaves it running"
            for job_id in WATCHED
            if not any(step.get("uses") in (stop, HOST_TIER) for step in ci_workflow.steps(jobs.get(job_id) or {"steps": []}))]


def park_findings(workflow):
    """A job that starts the stop keeps its build tree: each step that moves one out of or into the park names it, so `watch` spares it. @req CI-12"""
    stop = "./" + STOP_ACTION.rsplit("/", 1)[0]
    out = []
    for job_id, job in workflow["jobs"].items():
        steps = ci_workflow.steps(job)
        if not any(step.get("uses") == stop for step in steps):
            continue
        parks = [step for step in steps if PARK.search(str(step.get("name", "")))]
        out += [f"{job_id}/{step['name']}: its script does not name `ci-trees`, so the stop kills it and the build tree is lost"
                for step in parks if "ci-trees" not in str(step.get("run", ""))]
        if len(parks) == 1:
            out.append(f"{job_id}: it starts the stop and has a park step without the one that takes its build tree back, or the reverse")
    return out


def after_stop_findings(workflow):
    """A step meant to run after a red one (`always()` or `failure()`: a report, a cleanup) names a word the stop spares. @req CI-49"""
    return [f"{job_id}/{ci_workflow.step_key(step)}: it runs after a red step but names none of {', '.join(ci_stop_watch.SPARE)}, "
            "so a CI-9 stop fails it before it starts"
            for job_id in WATCHED for step in ci_workflow.steps((workflow.get("jobs") or {}).get(job_id) or {"steps": []})
            if "run" in step and re.search(r"\b(?:always|failure)\(\)", str(step.get("if", "")))
            and not any(word in str(step["run"]) for word in ci_stop_watch.SPARE)]


def stop_findings(action_text):
    """The step that starts `watch` must skip itself on the exempt head branch, or a red cheap job hides that pull request's OS steps. @req CI-9"""
    want = f"github.head_ref != '{EXEMPT_BRANCH}'"
    steps = (ci_workflow.parse(action_text).get("runs") or {}).get("steps") or []
    if [step.get("if") for step in steps if "ci_stop_watch.py" in str(step.get("run", ""))] == [want]:
        return []
    return [f"{STOP_ACTION}: the one step that runs `ci_stop_watch.py` lacks `if: {want}`, so a red cheap job stops the {EXEMPT_BRANCH} pull request's OS steps"]


def ends_red(last):
    """Whether a job's last step runs `red`, itself or through RED_STEPS, under `failure()`."""
    return ("ci_stop.py red" in str(last.get("run", "")) or last.get("uses") == RED_STEPS) and "failure()" in str(last.get("if", ""))


NPM = re.compile(r"(?:^|[\s;&|(])(?:npm|npx) ", re.M)
SHELL_SCRIPT = re.compile(r"(?<![\w./-])([\w./-]+\.sh)\b")


def calls_npm(script, root=ci_workflow.ROOT):
    """Whether a run block calls npm or npx, or runs a shell script that does without taking the image's Node by its path."""
    paths = [Path(root, name) for name in SHELL_SCRIPT.findall(script)]
    scripts = [text for text in (path.read_text() for path in paths if path.is_file()) if "/opt/node-v" not in text]
    return any(NPM.search(re.sub(r"^\s*#.*$", "", text, flags=re.M)) for text in [script, *scripts])


def npm_findings(workflow, root=ci_workflow.ROOT):
    """The first step of each job that calls npm before any actions/setup-node step."""
    out = []
    for job_id, job in (workflow.get("jobs") or {}).items():
        for step in ci_workflow.steps(job):
            if str(step.get("uses", "")).startswith("actions/setup-node@"):
                break
            if calls_npm(str(step.get("run", "")), root):
                out.append(f"{job_id}/{ci_workflow.step_key(step)}: calls npm, which the runners' image lacks, with no actions/setup-node step before it")
                break
    return out


def findings(workflow):
    """run_all_findings for each RUN_ALL job, the stop step's exception, then each step of any job with no timeout of its own within its job's."""
    out = [finding for job_id in RUN_ALL for finding in run_all_findings(job_id, ci_workflow.steps(workflow["jobs"][job_id]))]
    out += stop_findings(Path(ci_workflow.ROOT, STOP_ACTION).read_text())
    out += park_findings(workflow)
    out += after_stop_findings(workflow)
    action = Path(ci_workflow.ROOT, RED_STEPS, "action.yml")
    if "run: python3 tools/ci_stop.py red\n" not in (action.read_text() if action.exists() else ""):
        out.append(f"{RED_STEPS}/action.yml does not run `python3 tools/ci_stop.py red`")
    for job_id, job in (workflow.get("jobs") or {}).items():
        out += [f"{job_id}/{ci_workflow.step_key(step)}: no `timeout-minutes` at most its job's {job.get('timeout-minutes')}"
                for step in ci_workflow.steps(job)
                if not 0 < (step.get("timeout-minutes") or 0) <= (job.get("timeout-minutes") or 360)]
    return out + npm_findings(workflow) + drop_findings("", workflow) + upload_findings("", workflow)


# Read as bash reads a step's script, not line by line: what drops a test's failure under GitHub's `bash -e {0}`.
WORD = r"""(?:'[^']*'|"(?:\\.|[^"\\])*"|`[^`]*`|\$\((?:[^()]|\([^()]*\))*\)|\\.|[^\s;&|()'"`\\])+"""
SHELL = re.compile(r"\\\n|[ \t]+|#[^\n]*|\d*[<>]&\d*-?|&>>?|&&|\|\||;;|[;&|\n()]|" + WORD)
HEREDOC = re.compile(r"<<-?\s*['\"]?(\w+)")
SEPARATORS = ("&&", "||", ";;", ";", "&", "|", "\n")
GATES = ("ci_when.py", "ci_shard.py")   # their --check asks whether a step runs; it tests nothing
PROGRAM = re.compile(r"\$\(\s*(?:python3|node|bash|sh|npm|git)\b")
RAISES = re.compile(r"\bexit +(?:[1-9]|\"?\$)|^\s*false\b|\breturn +[1-9]|^\s*\w+=")   # an `||` handler that fails, or records it
LEADING = ("then", "else", "do", "done", "fi", "esac", "!")


def shell_tokens(script):
    """Words and separators of a script; a heredoc's body, comments, blanks and line continuations dropped."""
    lines, delimiter = [], None
    for line in script.splitlines():
        if delimiter:
            delimiter = None if line.strip() == delimiter else delimiter
            continue
        lines.append(line)
        found = HEREDOC.search(line.replace("<<<", ""))
        delimiter = found.group(1) if found else None
    return [token for token in SHELL.findall("\n".join(lines)) if token.strip(" \t") and token[0] != "#" and token != "\\\n"]


def group_end(tokens, start):
    """The index of the `}` or `)` that closes the group opened at `start`."""
    depth = 0
    for index in range(start, len(tokens)):
        depth += (tokens[index] in ("{", "(")) - (tokens[index] in ("}", ")"))
        if depth == 0:
            return index
    return len(tokens)


def shell_stages(tokens):
    """[stage, or a separator]: a stage is ('cmd', words) or ('group', tokens) for a { } or ( ) block."""
    out, index = [], 0
    while index < len(tokens):
        if tokens[index] in ("{", "("):
            end = group_end(tokens, index)
            out.append(("group", tokens[index + 1:end]))
            index = end + 1
        elif tokens[index] in SEPARATORS:
            out.append(tokens[index])
            index += 1
        else:
            end = next((later for later in range(index, len(tokens)) if tokens[later] in SEPARATORS), len(tokens))
            out.append(("cmd", tokens[index:end]))
            index = end
    return [stage for stage in out if stage != ("cmd", [])]


def keywords(words, state):
    """The command words without bash's keywords, updating state's condition, loop depth and set -e / pipefail."""
    words = list(words)
    while words and (words[0] in LEADING or words[0].endswith(")") and "(" not in words[0]):
        head = words.pop(0)
        state["loop"] += {"do": 1, "done": -1}.get(head, 0)
        state["condition"] = state["condition"] and head not in ("then", "do")
        state["negated"] |= head == "!"
    if words[:1] and words[0] in ("if", "elif", "while", "until"):
        state["condition"] = True
        words.pop(0)
    if words[:1] == ["set"]:
        set_options(words, state)
    header = words[:1] and words[0] in ("for", "case", "select") or words[-1:] and words[-1].endswith("()")
    return [] if header else words


def set_options(words, state):
    """`set -e`, `set +e` and `set -o pipefail`, in the order a script gives them."""
    flags = [word for word in words if word[:1] in "-+" and "e" in word and word not in ("-o", "+o")]
    state["stops"] = flags[-1][0] == "-" if flags else state["stops"]
    state["pipefail"] = state["pipefail"] or "pipefail" in words


def and_or_lists(tokens, state):
    """[(pipelines, operators, how it ends, state at its time)]: each pipeline a list of stages."""
    out, pipes, operators = [], [[]], []
    for stage in shell_stages(tokens) + ["\n"]:
        if stage in ("&&", "||"):
            pipes.append([])
            operators.append(stage)
        elif stage in ("\n", ";", ";;", "&"):
            if pipes[0]:
                out.append((pipes, operators, stage, dict(state)))
            pipes, operators = [[]], []
            state["negated"] = False
        elif stage != "|":
            words = keywords(stage[1], state) if stage[0] == "cmd" else None
            if stage[0] == "group" or words:
                pipes[-1].append(stage if words is None else ("cmd", words))
    return out


def is_test(words):
    """A command that tests: a test_* program, one given check, selftest or --check, ci_par, npm test or node --test."""
    names = [word.rsplit("/", 1)[-1] for word in words if not re.match(r"\w+=", word)][:4]
    if names[:1] in (["echo"], ["printf"]) or any(name in GATES for name in names):
        return False
    return (any(name.startswith("test_") or name == "ci_par.py" for name in names) or bool({"check", "selftest", "--check"} & set(names[1:3]))
            or names[:2] in (["npm", "test"], ["node", "--test"]))


def inner_script(words):
    """(script, stops on error, pipefail) of `bash -ec '...'` or `sh -c '...'`, else None."""
    flags = [word for word in words[1:] if word.startswith("-")]
    body = next((word for word in words[1:] if not word.startswith("-")), "")
    if words[:1] not in (["bash"], ["sh"]) or not any("c" in flag for flag in flags) or body[:1] not in "'\"" or not body:
        return None
    return body[1:-1], any("e" in flag for flag in flags), "pipefail" in words


def reaches(pipes, operators, index, final, stops):
    """Whether a failing pipeline `index` of an and-or list fails the script: a later `||` must fail too, else -e or the end."""
    handler = next((later + 1 for later in range(index, len(operators)) if operators[later] == "||"), None)
    if handler is not None:
        return bool(RAISES.search(" ".join(word for _, value in pipes[handler] for word in value)))
    return final or stops and index == len(pipes) - 1


def dropped(script, stops=True, pipefail=False, outer=True):
    """Each test in a script (text, or a group's tokens) whose failure cannot fail it; outer=False when its own status is dropped."""
    state = {"condition": False, "loop": 0, "negated": False, "stops": stops, "pipefail": pipefail}
    lists = and_or_lists(shell_tokens(script) if isinstance(script, str) else script, state)
    out = []
    for number, (pipes, operators, end, flags) in enumerate(lists):
        final = number == len(lists) - 1 and flags["loop"] == 0
        if flags["condition"] or flags["negated"]:   # a condition's status is read where it is written
            continue
        for index, pipe in enumerate(pipes):
            for place, (kind, value) in enumerate(pipe):
                counts = (outer and end != "&" and (place == len(pipe) - 1 or flags["pipefail"])
                          and reaches(pipes, operators, index, final, flags["stops"]))
                out += dropped_in_stage(kind, value, counts, flags)
    return out


def dropped_in_stage(kind, value, counts, flags):
    """dropped() for one stage: a group, `bash -c`, ci_par's members and ci_when's command are scripts of their own."""
    if kind == "group":
        return dropped(value, flags["stops"], flags["pipefail"], counts)
    words = value[value.index("--") + 1:] if "--" in value and any(word.endswith("ci_when.py") for word in value) else value
    inner = inner_script(words)
    if inner:
        return dropped(*inner, outer=counts)
    out = [found for member in queued_scripts(words) for found in dropped(member, outer=counts)]
    if is_test(words) and not counts:
        out.append(" ".join(words))
    elif is_test(words) and any(PROGRAM.search(word) for word in words if word[:1] != "'"):   # single quotes expand nothing here
        out.append(" ".join(words) + "  (a failing $( ) only empties the argument)")
    return out


def queued_scripts(words):
    """The scripts a ci_par call runs, each under `bash -e`; none for any other command."""
    if not any(word.endswith("ci_par.py") for word in words):
        return []
    return [word[1:-1].split(" :: ", 1)[-1] for word in words if word[:1] in "'\"" and word[-1:] == word[:1]]


def shell_of(step, job, workflow):
    """Whether the step's shell sets pipefail: GitHub's `shell: bash` does, its default `bash -e {0}` does not."""
    shell = (step.get("shell") or ((job.get("defaults") or {}).get("run") or {}).get("shell")
             or ((workflow.get("defaults") or {}).get("run") or {}).get("shell") or "")
    return shell == "bash" or "pipefail" in shell


def drop_findings(label, workflow):
    """One finding per run block of any job in which a test can fail and leave the step green."""
    out = []
    for job_id, job in (workflow.get("jobs") or {}).items():
        for step in ci_workflow.steps(job):
            found = dropped(str(step.get("run") or ""), pipefail=shell_of(step, job, workflow)) if step.get("run") else []
            if found:
                out.append(f"{label}{job_id}/{ci_workflow.step_key(step)}: {len(found)} test(s) can fail and leave the step green "
                           f"({'; '.join(command[:90] for command in found)}): give each a line of its own, or run them through ci_par")
    return out


def upload_findings(label, workflow):
    """One finding per actions/upload-artifact step without `retention-days` (the repository's default keeps it for months) or without
    `overwrite: true`: a rerun then leaves two packages of one name, and a download takes the higher id, which can be the older one."""
    uploads = [(job_id, step) for job_id, job in (workflow.get("jobs") or {}).items() for step in ci_workflow.steps(job)
               if str(step.get("uses", "")).startswith("actions/upload-artifact@")]
    needed = {"`retention-days`": lambda given: "retention-days" in given, "`overwrite: true`": lambda given: given.get("overwrite") is True}
    return [f"{label}{job_id}/{ci_workflow.step_key(step)}: an upload-artifact step without {name}"
            for job_id, step in uploads for name, held in needed.items() if not held(step.get("with") or {})]


def other_workflows(root=ci_workflow.ROOT):
    """(label, workflow) of every workflow but build.yml and every composite action, as one job each."""
    for path in sorted((root / ".github" / "workflows").glob("*.yml")):
        if path.name != Path(ci_workflow.WORKFLOW).name:
            yield f"{path.name}: ", ci_workflow.parse(path.read_text())
    for path in sorted((root / ".github" / "actions").glob("*/action.y*ml")):
        steps = (ci_workflow.parse(path.read_text()).get("runs") or {}).get("steps") or []
        yield f"{path.parent.name}/action.yml: ", {"jobs": {"action": {"steps": steps}}}


def awaited(jobs, name):
    """None while the job called `name` runs; else (passed, why). A run without it fails: a renamed job must not pass unseen."""
    mine = [job for job in jobs if job.get("name") == name]
    if not mine:
        return False, f"this run has no job named {name!r}"
    if any(job.get("status") != "completed" for job in mine):
        return None
    bad = [str(job.get("conclusion")) for job in mine if job.get("conclusion") != "success"]
    return (False, f"{name}: {', '.join(bad)}") if bad else (True, f"{name}: success")


def all_jobs(read=fetch, environ=os.environ):
    """Every job of this run, its newest attempt, page by page."""
    jobs, page = [], 1
    while True:
        found = read(LATEST.format_map({**environ, "page": page}))["jobs"]
        jobs += found
        if len(found) < 100:
            return jobs
        page += 1


def await_poll(name, read, environ, job_url, failures):
    """One poll of await: (found, what it saw, the job's URL once known, failed reads in a row)."""
    try:
        jobs = [read(job_url)] if job_url else all_jobs(read, environ)
    except Exception as error:   # urllib, json or a missing variable
        code, now = getattr(error, "code", None), f"this run's jobs could not be read ({type(error).__name__}: {error})"
        if code in AWAIT_FATAL:
            return (False, now), now, job_url, failures + 1
        if failures + 1 >= AWAIT_FAILURES:
            return (False, f"{now}, {failures + 1} times in a row"), now, job_url, failures + 1
        return None, now, job_url, failures + 1
    found = awaited(jobs, name)
    mine = [job for job in jobs if job.get("name") == name]
    job_url = mine[0].get("url") if len(mine) == 1 and found is None else job_url
    return found, "running" if found is None else found[1], job_url, 0


def await_job(name, read=fetch, environ=os.environ, wait=time.sleep):
    """Wait for this run's job `name` to end: the run's job list once, then that one job; 0 when it passed, else 1 with the reason."""
    job_url, said, failures = None, None, 0
    while True:
        found, now, job_url, failures = await_poll(name, read, environ, job_url, failures)
        if now != said:
            print(f"await {name}: {now}", flush=True)
            said = now
        if found is not None:
            if not found[0]:
                print(f"::error::{found[1]}: this required job stands for it, so it fails too; read that job's red steps")
            return 0 if found[0] else 1
        wait(AWAIT_PAUSE * (1 + min(failures, 3)))   # a failed read backs off: a rate limit is not hammered


def red_steps(jobs, runner, stopped_since=None):
    """(names of the red steps, how many started after the CI-9 stop) of the running job on `runner`; None if none is."""
    mine = [job for job in jobs if job.get("runner_name") == runner and job.get("status") != "completed"]
    if len(mine) != 1:
        return None
    red = [step for step in mine[0].get("steps") or [] if step.get("conclusion") == "failure" and step.get("name") != GROUP]
    stopped = [step for step in red if stopped_since and (step.get("started_at") or "") >= stopped_since]
    return [step["name"] for step in red if step not in stopped], len(stopped)


def red(read=poll, environ=os.environ, wait=time.sleep):
    """Print one ::error:: line per red step of this job (GitHub lists a finished step a few seconds late); always 1."""
    stop = Path(environ.get("RUNNER_TEMP", "."), "ci9-stop")
    since = (datetime.datetime.fromtimestamp(stop.stat().st_mtime, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
             if stop.exists() else None)
    found, why = None, "no running job of this run attempt is on this runner"
    for attempt in range(3):
        try:
            found = red_steps(read(JOBS.format_map(environ)), environ.get("RUNNER_NAME"), since)
        except Exception as error:   # urllib, json or a missing variable: said below, never a pass
            found, why = None, f"this run attempt's jobs could not be read ({type(error).__name__}: {error})"
        if found and (found[0] or found[1]) or attempt == 2:
            break
        wait(5)
    if found is None:
        print(f"::error::a step of this job is red, and its name could not be read: {why}")
        return 1
    names, stopped = found
    for name in names:
        print(f"::error::red step: {name}")
    if stopped:
        print(f"::error::{stopped} step(s) started after the CI-9 stop and were stopped, not run: {stop.read_text().strip()}")
    if not names and not stopped:
        print("::error::a step of this job is red, and GitHub lists none yet: read the steps above")
    return 1


def selftest():
    ok = True

    def check(name, cond):
        nonlocal ok
        ok &= bool(cond)
        print(f"  {'ok' if cond else 'FAIL'}  {name}")

    j = lambda n, c: {"name": n, "conclusion": c}
    check("both running: go on", verdict([j(LOGIC, None), j(VALIDATE, None)]) is None)
    check("both passed: go on", verdict([j(LOGIC, "success"), j(VALIDATE, "success")]) is None)
    check("logic failed: stop", verdict([j(LOGIC, "failure"), j(VALIDATE, None)]) == f"{LOGIC}: failure")
    check("validate timed out: stop", verdict([j(VALIDATE, "cancelled")]) == f"{VALIDATE}: cancelled")
    check("a failed logic part stops, and is named by its job", verdict([j(f"{LOGIC}: part 2", "failure")]) == f"{LOGIC}: part 2: failure"
          and announcement(f"{LOGIC}: part 2: failure") == f"::error::cancelled because {LOGIC} failed first (CI-9 stop)\n")
    check("a passed logic part goes on", verdict([j(f"{LOGIC}: part 1", "success"), j(f"{LOGIC}: part 2", None)]) is None)
    check("two parts and their aggregate failing name the context once, and a look-alike name is no part",
          announcement(verdict([j(f"{LOGIC}: part 1", "failure"), j(f"{LOGIC}: part 2", "failure"), j(LOGIC, "failure")]))
          == f"::error::cancelled because {LOGIC} failed first (CI-9 stop)\n" and verdict([j(f"{LOGIC}X", "failure")]) is None)
    check("another job failing is not this one's business", verdict([j("lvglcmp", "failure")]) is None)
    t = "/w/_temp"
    table = {1: (0, "bash", ["bash"]), 9: (1, "Runner.Listener", []), 10: (9, "Runner.Worker", []),
             11: (10, "bash", ["bash", "-e", f"{t}/a.sh"]), 12: (11, "python3", ["python3", "x.py"]),
             13: (12, "node", ["node"]), 14: (10, "bash", ["bash", "-e", f"{t}/park.sh"]),
             15: (10, "node", ["node", "/w/_actions/upload/dist/index.js"]),
             16: (1, "python3", ["python3", "tools/ci_stop_watch.py"])}
    body = {f"{t}/a.sh": "python3 x.py", f"{t}/park.sh": 't="$GITHUB_WORKSPACE/../../ci-trees/os"'}
    v = victims(table, t, read=body.__getitem__)
    check("a running step and all it started are stopped", v == [11, 12, 13])
    check("the park step, an action, the runner and the watcher are not", not {1, 9, 10, 14, 15, 16} & set(v))
    wrapper = ["bash", "--noprofile", "--norc", "-c", "TIMEFORMAT=...; time bash -e $1", "ci-cpu"]
    members = {**table, 21: (10, "bash", [*wrapper, f"{t}/m1.sh"]), 22: (21, "bash", ["bash", "-e", f"{t}/m1.sh"]),
               23: (22, "qemu-system-xte", ["qemu-system-xtensa"]), 24: (10, "bash", [*wrapper, f"{t}/m2.sh"]),
               25: (24, "bash", ["bash", "-e", f"{t}/m2.sh"]), 26: (25, "python3", ["python3", "y.py"])}
    stopped = set(victims(members, t, read={**body, f"{t}/m1.sh": "python3 y.py", f"{t}/m2.sh": "python3 z.py"}.__getitem__))
    check("every member of a `parallel:` block running under its CPU shell is stopped, with all it started",
          {21, 22, 23, 24, 25, 26} <= stopped and not {14, 15, 16} & stopped)
    check("the line names the job that failed first", announcement(f"{LOGIC}: failure") ==
          f"::error::cancelled because {LOGIC} failed first (CI-9 stop)\n")
    step = subprocess.Popen(["bash", "-c", "sleep 30"], stdout=subprocess.PIPE)
    wall = {1: (0, "Runner.Worker", []), step.pid: (1, "bash", [])}
    announce(wall, [step.pid], announcement(f"{LOGIC}: failure"))
    got = os.read(step.stdout.fileno(), 200).decode()
    step.kill()
    check("the stopped step's own stdout receives the line", "failed first (CI-9 stop)" in got)
    selftest_guard(check)
    selftest_after_stop(check)
    selftest_pull_request(check)
    selftest_red(check)
    selftest_exempt(check)
    selftest_await(check)
    selftest_npm(check)
    selftest_upload(check)
    return 0 if ok else 1


def selftest_upload(check):
    """An upload without `retention-days` or `overwrite: true` is named, in a `parallel:` block too; one with both, and a download, pass."""
    upload = {"uses": "actions/upload-artifact@v4", "with": {"name": "x", "path": "x", "retention-days": 1, "overwrite": True}}
    bare = {"uses": "actions/upload-artifact@v4", "with": {"name": "x", "path": "x", "overwrite": True}}
    doubled = {"uses": "actions/upload-artifact@v4", "with": {"name": "x", "path": "x", "retention-days": 1}}
    flow = lambda *steps: {"jobs": {"logic": {"steps": list(steps)}}}   # namecheck: ok a one-line fixture builder
    check("an upload with its retention and a download pass", not upload_findings("", flow(upload, {"uses": "actions/download-artifact@v4"})))
    check("an upload without its retention is named, alone and inside a parallel block",
          upload_findings("w.yml: ", flow(upload, bare)) == ["w.yml: logic/actions/upload-artifact@v4: an upload-artifact step without `retention-days`"]
          and len(upload_findings("", flow({"parallel": [bare]}))) == 1)
    check("an upload that leaves a rerun's older package beside its own is named",
          upload_findings("", flow(upload, doubled)) == ["logic/actions/upload-artifact@v4: an upload-artifact step without `overwrite: true`"])


def selftest_guard(check):
    """After the stop, a step under the CPU shell or plain bash fails before its first line; a SPARE one and any before it run."""
    guard = Path(__file__).resolve().parent / "ci_stop_guard.sh"
    with tempfile.TemporaryDirectory() as temp:
        def step(body, wrapper=True):
            script = Path(temp) / "step.sh"
            script.write_text(body)
            command = (["bash", "--noprofile", "--norc", "-c", "time bash -e $1", "ci-cpu", str(script)] if wrapper
                       else ["bash", "--noprofile", "--norc", "-eo", "pipefail", str(script)])
            done = subprocess.run(command, capture_output=True, text=True, env=dict(os.environ, RUNNER_TEMP=temp, BASH_ENV=str(guard)))
            return done.returncode, done.stdout
        check("before the stop, a step runs", step("echo ran") == (0, "ran\n"))
        (Path(temp) / "ci9-stop").write_text(f"CI-9: {LOGIC}: failure, so this job stopped\n")
        code, out = step("echo ran")
        check("after it, a step fails before its first line and says why", code == 137 and "ran" not in out
              and "cancelled before it started: CI-9" in out)
        check("so does a plain bash step", step("echo ran", wrapper=False)[0] == 137)
        check("a step naming ci9-stop or ci-trees still runs", step("echo ran # ci9-stop") == (0, "ran\n")
              and step("echo ran; true ci-trees") == (0, "ran\n"))
        check("the guard spares what the watcher spares",
              all(step(f"echo ran  # {word}") == (0, "ran\n") for word in ci_stop_watch.SPARE))
        check("the verdict step still runs", step("echo ran; true python3 tools/ci_stop.py red") == (0, "ran\n"))
        check("a script the step starts is not judged by the guard", step(f"printf 'echo inner' > {temp}/x; bash {temp}/x # ci-trees")
              == (0, "inner\n"))


def selftest_after_stop(check):
    """A report or cleanup step (always(), failure()) that names no spared word is found; one that does, and a plain one, are not."""
    def flow(*steps):
        return {"jobs": {"logic": {"steps": [{"name": name, "if": when, "run": run, "timeout-minutes": 1} for name, when, run in steps]}}}
    found = after_stop_findings(flow(("report", "always() && x", "cat memguard"), ("named", "failure()", "python3 tools/ci_stop.py red"),
                                     ("plain", "!cancelled()", "make test"), ("park", "always()", 'mv "$HOME/ci-trees/os" .')))
    check("a cleanup or report step the guard would stop is named, and only it", len(found) == 1 and found[0].startswith("logic/report"))


def selftest_npm(check):
    node = {"uses": "actions/setup-node@v4"}
    runs = lambda script: {"name": "a", "run": script}
    with tempfile.TemporaryDirectory() as root:
        Path(root, "page.sh").write_text("cd docs\nbounded 300 npm ci\n")
        Path(root, "image.sh").write_text("node=$(ls -d /opt/node-v*/bin)\nnpm install\n")
        found = lambda *steps: npm_findings({"jobs": {"docs": {"steps": list(steps)}}}, root)
        check("npm with no Node step before it is named", len(found(runs("cd docs && npm ci"), node)) == 1)
        check("npm in a script the step runs is named", len(found(runs("bash page.sh build"))) == 1)
        check("npm after a Node step passes, as do a script that finds the image's Node and a word that holds npm",
              not found(node, runs("npm ci")) + found(runs("bash image.sh")) + found(runs("python3 page_npm.py check")))


def selftest_pull_request(check):
    """A pull request stops at its first red required step, except in the job that holds it; other events keep the old rule."""
    def job(name, runner, *steps, conclusion=None):
        return {"name": name, "runner_name": runner, "conclusion": conclusion,
                "steps": [{"name": step, "conclusion": end, "completed_at": when} for step, end, when in steps]}
    jobs = [job(f"{LOGIC}: part 2", "r1", ("lint", "success", "10:00"), ("names", "failure", "10:02")),
            job(f"{VALIDATE}: part 1", "r2", ("docs", "failure", "10:01"), (GROUP, "failure", "10:00")),
            job("android app (POC)", "r3", ("build", "failure", "09:00")),
            job("panel app (esp32c3-4mb)", "r4", ("compose", "failure", "09:30"))]
    check("the earliest red step of a required job is the cause; a job no required check reads and the block's own row are not",
          first_red(jobs) == ("10:01", f"{VALIDATE}: part 1", "docs", "r2"))
    check("every other job stops, naming it", pull_request_verdict(jobs, "r1") == f"{VALIDATE}: part 1: docs: failure"
          and announcement(pull_request_verdict(jobs, "r1")) == f"::error::cancelled because {VALIDATE} failed first (CI-9 stop)\n")
    check("the job holding it runs on", pull_request_verdict(jobs, "r2") is None)
    check("only red in jobs no required check reads: go on", pull_request_verdict(jobs[2:], "r1") is None)
    lost = [job("probe (esp32s3)", "", conclusion="failure"), job("probe (esp32c3)", "r5", conclusion="failure")]
    lost[0]["completed_at"] = "11:00"
    check("a red required job with no steps (a lost runner) is the cause too; a probe chip no rule requires is not",
          pull_request_verdict(lost, "r1") == "probe (esp32s3): the job: failure")
    check("a shard of the OS job and the kernels the panel awaits feed a required check, a look-alike does not",
          feeds_required("the OS, booted on a host: the host renderer (shard 3)") and feeds_required("panel kernels on QEMU: frames")
          and not feeds_required("probe (esp32c3)") and not feeds_required(f"{LOGIC}X"))
    check("a pull request judges by the first red step in every job; a push or schedule only in the OS jobs, by logic and validate, never in panel, whose legs publish main's size figures",
          ci_stop_watch.judge({"GITHUB_EVENT_NAME": "pull_request", "RUNNER_NAME": "r1", "GITHUB_JOB": "android"})(jobs) == f"{VALIDATE}: part 1: docs: failure"
          and (ci_stop_watch.judge({"GITHUB_EVENT_NAME": "push", "GITHUB_JOB": "os-e2e"}),
               ci_stop_watch.judge({"GITHUB_EVENT_NAME": "push", "GITHUB_JOB": "panel"})) == (verdict, None)
          and ci_stop_watch.judge({"GITHUB_EVENT_NAME": "schedule", "GITHUB_JOB": "logic"}) is None)
    limited = urllib.error.HTTPError("u", 403, "rate limited", {"X-RateLimit-Remaining": "0", "X-RateLimit-Reset": "1060"}, None)
    denied = urllib.error.HTTPError("u", 403, "forbidden", {"X-RateLimit-Remaining": "12"}, None)
    check("a rate-limited read waits for the reset, at most two minutes, another error does not; polls slow as the hour's reads run low",
          limited_pause(limited, now=lambda: 1000) == 60 and limited_pause(limited, now=lambda: 0) == 120
          and ci_stop_watch.pause("4000") == ci_stop_watch.POLL_SECONDS and ci_stop_watch.pause("900") == 60
          and ci_stop_watch.pause("12") == 120 and ci_stop_watch.pause(None) == ci_stop_watch.POLL_SECONDS
          and limited_pause(denied) == 0 and limited_pause(OSError("blip")) == 0
          and limited_pause(urllib.error.HTTPError("u", 429, "slow down", {"Retry-After": "Wed, 09 Dec 2026 18:00:00 GMT"}, None)) == 120)
    selftest_panel_legs(check, job, jobs[0])
    comma = [job("probe (esp32)", "r6", ("Build, then merge", "failure", "08:00"))]
    check("a step name with a comma still names its job alone", announcement(pull_request_verdict(comma, "r1"))
          == "::error::cancelled because probe (esp32) failed first (CI-9 stop)\n")


def selftest_panel_legs(check, job, logic):
    """A panel leg stops only for logic or validate, never for a probe, an OS shard or another leg: its size figures are its own (CAP-9)."""
    budget = job("panel app (esp32s3)", "r7", ("Flash, internal RAM and LVGL held to their baselines", "failure", "08:00"))
    shard = job("the OS, booted on a host: the host renderer (shard 4)", "r8", ("The dev Python session on the host", "failure", "07:00"))
    leg = ci_stop_watch.judge({"GITHUB_EVENT_NAME": "pull_request", "RUNNER_NAME": "r4", "GITHUB_JOB": "panel"})
    other = ci_stop_watch.judge({"GITHUB_EVENT_NAME": "pull_request", "RUNNER_NAME": "r4", "GITHUB_JOB": "logic"})
    check("a panel leg stops for no sibling leg's or OS shard's red step, so every chip keeps its size figures, but still for logic or validate",
          leg([budget, shard]) is None and leg([budget, shard, logic]) == f"{LOGIC}: part 2: names: failure"
          and other([budget, shard]) == "the OS, booted on a host: the host renderer (shard 4): The dev Python session on the host: failure")


def selftest_await(check):
    """await: waits while the job runs, passes on its success alone, fails on any other end, on its absence and on reads that keep failing."""
    job = lambda status, conclusion=None, name="k": {"name": name, "status": status, "conclusion": conclusion, "url": "job/7"}
    check("a running job is waited for", awaited([job("in_progress"), job("completed", "success", "x")], "k") is None)
    check("a queued job is waited for", awaited([job("queued")], "k") is None)
    check("success passes", awaited([job("completed", "success")], "k") == (True, "k: success"))
    check("failure, cancelled, timed out and skipped fail", all(not awaited([job("completed", end)], "k")[0]
                                                               for end in ("failure", "cancelled", "timed_out", "skipped")))
    check("a run without the job fails, naming it", awaited([job("completed", "success", "x")], "k") == (False, "this run has no job named 'k'"))
    environ = {"GITHUB_API_URL": "a", "GITHUB_REPOSITORY": "o/r", "GITHUB_RUN_ID": "1"}
    pages = {"1": {"jobs": [job("completed", "success", "x")] * 100}, "2": {"jobs": [job("completed", "failure")]}}
    check("the second page is read", len(all_jobs(lambda url: pages[url.rsplit("=", 1)[1]], environ)) == 101)

    def replying(*replies):
        asked, queue = [], list(replies)

        def read(url):
            asked.append(url)
            reply = queue.pop(0)
            if isinstance(reply, Exception):
                raise reply
            return reply
        return read, asked

    def quiet(read):
        with contextlib.redirect_stdout(io.StringIO()):
            return await_job("k", read, environ, wait=lambda _: None)

    read, asked = replying(OSError("HTTP 502"), {"jobs": [job("in_progress")]}, job("in_progress"), job("completed", "success"))
    check("a failed read and a running job are polls; its success then passes", quiet(read) == 0)
    check("once found, the one job is read, not the run's list", asked[2:] == ["job/7", "job/7"])
    check("its failure fails", quiet(replying({"jobs": [job("completed", "failure")]})[0]) == 1)
    gone = urllib.error.HTTPError("u", 404, "Not Found", None, None)
    check("a 404 fails at once", quiet(replying(gone)[0]) == 1)
    check("reads that keep failing fail, not hang", quiet(replying(*[OSError("HTTP 403")] * AWAIT_FAILURES)[0]) == 1)


def selftest_red(check):
    """A red early step, held against the rule GitHub applies to the steps after it, and named at the end."""
    def job_with(condition, last="python3 tools/ci_stop.py red", run="true  # ci9-stop", minutes=5, setup="!cancelled()"):
        steps = [{"id": "gate", "run": "true"}, {"name": "build", "if": f"steps.gate.outputs.run == 'true' && {setup}", "run": "true"},
                 *({"name": until, "if": "steps.gate.outputs.run == 'true' && !cancelled()", "run": "exit 1"} for until in SETUP_UNTIL.values()),
                 {"name": "later", "if": condition, "run": run}, {"name": "off", "if": False, "run": "true"},
                 {"name": "names", "if": "failure() && steps.gate.outputs.run == 'true'", "run": last}]
        steps = [dict(step, **{"timeout-minutes": minutes}) for step in steps]
        return {"jobs": {job_id: {"timeout-minutes": 10, "steps": steps} for job_id in RUN_ALL}}

    plain = findings(job_with("steps.gate.outputs.run == 'true'"))
    check("a step after a red one with a plain `if:` is named in each OS, logic and validate job, and only it",
          plain == [f"{job_id}/later: its `if:` names no status function, so a red step before it skips it" for job_id in RUN_ALL])
    check("`!cancelled()`, `always()`, `failure()` or an explicit `success()` runs it, and `if: false` is no skip",
          not any(findings(job_with(f"steps.gate.outputs.run == 'true' && {status}"))
                  for status in ("!cancelled()", "always()", "failure()", "success()")))
    check("a job that does not end naming its red steps is named",
          findings(job_with("!cancelled()", last="true  # ci9-stop"))[-1] == f"{RUN_ALL[-1]}: its last step does not run `python3 tools/ci_stop.py red` under `failure()`"
          and not run_all_findings("panel", [{"name": SETUP_UNTIL["panel"]}, {"if": "failure()", "uses": RED_STEPS}]))
    setup = findings(job_with("!cancelled()", setup="true"))
    check("a plain `if:` in the setup of panel or lvglcmp is no finding, in another job it is, and so is a setup step that is gone",
          [finding.split(":")[0] for finding in setup] == [f"{job_id}/build" for job_id in RUN_ALL if job_id not in SETUP_UNTIL]
          and run_all_findings("panel", [{"name": "build", "run": "true"}]) == [
              f"panel: no step is called {SETUP_UNTIL['panel']!r}, so the steps that must run after a red one are unknown"])
    serial = "python3 tools/ci_when.py --step x --check || exit 0\npython3 a/test_one.py   # why\nHOST=1 python3 b/test_two.py"
    check("two tests one per line, a check and a selftest joined by &&, or a test behind ci_when's -- are named in the OS jobs only",
          [finding.split(":")[0] for finding in findings(job_with("!cancelled()", run=serial))] == ["os-e2e/later", "os-e2e-web/later"]
          and tests("python3 t.py selftest && python3 t.py check") == 2
          and tests("python3 tools/ci_when.py --step x -- python3 c/test_three.py\nnode d/test_four.js") == 2)
    check("tests run through ci_par, a build and a gate are not",
          not findings(job_with("!cancelled()", run="python3 lumilang/render_harness/build.py\npython3 tools/ci_par.py -j 1 "
                                "'python3 a/test_one.py' \\\n  'python3 b/test_two.py'")))
    check("a step with no timeout, or one past its job's, is named in any job",
          len(findings(job_with("!cancelled()", minutes=None))) == (5 + len(SETUP_UNTIL)) * len(RUN_ALL)
          and findings(job_with("!cancelled()", minutes=11))[0] == "os-e2e/true: no `timeout-minutes` at most its job's 10")
    try:
        workflow = ci_workflow.load()
        real = findings(workflow) + watched_findings(workflow)
    except (ValueError, KeyError) as error:
        real = [f"build.yml: {error}"]
    check("build.yml keeps every rule: each step runs after a red one, hides no test and has its timeout; each job names its reds",
          not real)

    def step(name, conclusion, started="2026-11-16T08:00:00Z"):
        return {"name": name, "conclusion": conclusion, "started_at": started}
    mine = {"runner_name": "r1", "status": "in_progress", "steps": [
        step("gate", "success"), step("first red", "failure"), step(GROUP, "failure"), step("member red", "failure"),
        step("stopped", "failure", "2026-11-16T08:05:00Z"), step("names", None)]}
    jobs = [{"runner_name": "r1", "status": "completed", "steps": [step("old", "failure")]}, mine,
            {"runner_name": "r2", "status": "in_progress", "steps": [step("theirs", "failure")]}]
    check("the red steps of the running job on this runner are named, the block's own row and other jobs' not",
          red_steps(jobs, "r1") == (["first red", "member red", "stopped"], 0))
    check("a step that started after the CI-9 stop is counted, not named", red_steps(jobs, "r1", "2026-11-16T08:04:59Z")
          == (["first red", "member red"], 1))
    check("no running job on this runner is no answer", red_steps(jobs, "r9") is None)
    import contextlib
    import io
    runner = {"RUNNER_NAME": "r1", "RUNNER_TEMP": "/nonexistent", "GITHUB_API_URL": "a", "GITHUB_REPOSITORY": "o/r",
              "GITHUB_RUN_ID": "7", "GITHUB_RUN_ATTEMPT": "2"}
    asked = []

    def reader(answer):
        def read(url):
            asked.append(url)
            if answer is None:
                raise OSError("no answer")
            return answer
        return read
    for name, answer, want in (("named", jobs, "::error::red step: member red"),
                               ("unreadable", None, "its name could not be read: this run attempt's jobs"),
                               ("listed late", [dict(mine, steps=[])], "GitHub lists none yet")):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = red(reader(answer), runner, wait=lambda seconds: None)
        check(f"`red` exits 1 and says so when the steps are {name}", code == 1 and want in out.getvalue())
    check("`red` reads this run attempt's jobs", asked[0] == "a/repos/o/r/actions/runs/7/attempts/2/jobs?per_page=100")
    selftest_dropped(check)
    selftest_park(check)


def selftest_exempt(check):
    """The step that starts the stop skips the exempt pull request; copies with that dropped or aimed at another branch are named."""
    real = Path(ci_workflow.ROOT, STOP_ACTION).read_text()
    unguarded = real.replace(f"      if: github.head_ref != '{EXEMPT_BRANCH}'\n", "")
    elsewhere = real.replace(EXEMPT_BRANCH, "main")
    check("the step that runs `watch` skips the exempt head branch", not stop_findings(real))
    check("a mutant without that `if:` fails, and so does one that names another branch",
          unguarded != real and elsewhere != real and len(stop_findings(unguarded)) == 1 and len(stop_findings(elsewhere)) == 1)


def selftest_park(check):
    """A job that starts the stop: its park steps named for the park pass, one that does not name it or a job without them is found."""
    stop = {"uses": "./" + STOP_ACTION.rsplit("/", 1)[0]}
    take, park = {"name": "Take the parked build trees back (CI-12)", "run": "mv ../ci-trees/x ."}, {"name": "Park the build trees (CI-12)", "run": "mv x ../ci-trees/"}
    job = lambda *steps: {"jobs": {"panel": {"steps": list(steps)}}}   # namecheck: ok a two-line fixture builder
    check("a stopping job whose take-back and park steps name ci-trees passes, and a job that never stops is not judged",
          not park_findings(job(stop, take, park)) and not park_findings(job(take)))
    check("a park step that does not name ci-trees is found, and so is a stopping job with a take-back and no park; one with no tree passes",
          len(park_findings(job(stop, take, dict(park, run="mv x /elsewhere")))) == 1 and len(park_findings(job(stop, take))) == 1
          and not park_findings(job(stop)))
    check("the host tree's steps count as park steps", all(PARK.search(name) for name in (
        "Take the parked host build tree back (CI-12)", "Park the host build tree (CI-12)", "Park the build tree (CI-12)")))
    watched = {"jobs": {job_id: {"steps": [stop]} for job_id in WATCHED}}
    check("every heavy job starting the stop passes, through os-host-tier too; one that does not is named",
          not watched_findings(watched) and not watched_findings({"jobs": dict(watched["jobs"], **{"os-e2e": {"steps": [{"uses": HOST_TIER}]}})})
          and watched_findings({"jobs": dict(watched["jobs"], lvglcmp={"steps": [take]})}) == [
              f"lvglcmp: it never starts the stop ({stop['uses']}), so a pull request's first red required step leaves it running"])


def selftest_dropped(check):
    """Each way a test's failure leaves its step green under `bash -e`, and the forms that keep it."""
    batch20 = ("python3 tools/ci_shard.py --step 'os-e2e/A state look' --check || exit 0\npython3 lumilang/test_focus_layers.py\n"
               "python3 lumilang/test_states.py && python3 lumilang/test_text_label.py && python3 lumilang/test_focus_edit.py\n"
               "python3 lumilang/test_focus_spatial.py")
    check("batch 20's press step drops each test of its && chain but the last, and nothing else",
          dropped(batch20) == ["python3 lumilang/test_states.py", "python3 lumilang/test_text_label.py"])
    lose = {"|| true": "python3 t.py check || true\necho", "a pipe without pipefail": "python3 a/test_q.py | tee x",
            "a group behind || true": "{ python3 a/test_q.py; echo; } || true", "&& in a loop": "for t in a b; do python3 x/test_$t.py && echo; done",
            "sh -c without -e": "sh -c 'python3 a/test_a.py; echo'", "a ci_par member": "python3 tools/ci_par.py -j 1 'python3 a/test_a.py && x; y'",
            "a background test": "python3 a/test_a.py &\nwait", "ci_par itself behind || true": "python3 tools/ci_par.py 'echo' || true",
            "a lister's output in $( )": 'python3 w.py check --examples "$(python3 x.py --names)"'}
    check("a test is found dropped behind " + ", ".join(lose), all(dropped(script) for script in lose.values()))
    keep = {"the last list": "echo\npython3 a/test_x.py && python3 b/test_y.py", "|| rc=1": "python3 t.py check || rc=1\nexit $rc",
            "|| { ...; exit 1; }": "python3 a.py check || { echo bad; exit 1; }\necho", "pipefail": "set -o pipefail\npython3 a/test_q.py | tee x\necho",
            "a condition": "if python3 a/test_q.py; then echo; fi\necho", "bash -ec": "bash -ec 'python3 a/test_a.py; echo'",
            "a heredoc": "cat <<'EOF'\npython3 a/test_a.py && x\nEOF\necho", "a gate": "python3 tools/ci_when.py --step x --check || exit 0\necho",
            "a name read first": 'names=$(python3 x.py --names); python3 w.py check --examples "$names"\necho'}
    check("none is found in " + ", ".join(keep), not any(dropped(script) for script in keep.values()))
    workflow = {"jobs": {"logic": {"steps": [{"name": "chain", "run": batch20}, {"name": "piped", "shell": "bash", "run": "python3 a/test_q.py | tee x"}]}}}
    check("a run block of any job is named once with its count, and `shell: bash` sets pipefail",
          [finding.split(" (")[0] for finding in drop_findings("w.yml: ", workflow)] == ["w.yml: logic/chain: 2 test(s) can fail and leave the step green"])


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "red":
        sys.exit(red())
    if cmd == "await" and len(sys.argv) == 3:
        sys.exit(await_job(sys.argv[2]))
    if cmd == "check":
        workflow = ci_workflow.load()
        found = findings(workflow) + watched_findings(workflow) + [finding for label, workflow in other_workflows()
                                                                   for finding in drop_findings(label, workflow) + upload_findings(label, workflow)]
        print("\n".join(found) or f"ci_stop check: every step of {', '.join(RUN_ALL)} (of {' and '.join(SETUP_UNTIL)} after their setup) "
              "runs after a red one, and each job ends "
              f"naming them; no step of {', '.join(OS_JOBS)} hides a test behind a red one; every step has its timeout; no run block "
              "of any workflow drops a test's failure; every upload names its retention; the step that starts the stop skips the exempt pull request; "
              f"{', '.join(WATCHED)} start the stop")
        sys.exit(1 if found else 0)
    if cmd == "selftest":
        sys.exit(selftest())
    print(__doc__)
    sys.exit(0 if cmd in ("-h", "--help") else 2)
