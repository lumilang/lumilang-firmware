#!/usr/bin/env python3
"""ci_verdict - a pull request's step that passed on these exact inputs reports that pass instead of running again. @req CI-61

    python3 tools/ci_verdict.py prepare --job JOB    the job's look-up step: writes the context, prints prefix= to $GITHUB_OUTPUT
    python3 tools/ci_verdict.py collect --job JOB --status S    the job's keep step: this run's passes over the restored ones, save= and prefix= to $GITHUB_OUTPUT
    python3 tools/ci_verdict.py steps [--job JOB]    which build.yml steps may reuse a pass, and the producers each one follows
    python3 tools/ci_verdict.py selftest

ci_when.py asks `reused()` once a diff says a step must run: on a pull_request event, a step listed in its job's look-up
step whose digest (its job's build.yml text, the matrix leg, the runner's packages, every file it or a producer before it
reads at HEAD and at the base, and the CI tools) equals the one its last pass on this pull request stored is reported as
passed there, with that run's links. ci_generate.py expands `#@ci-verdict look-up` and `#@ci-verdict keep` into steps
using .github/actions/verdict-look-up and verdict-keep, whose actions/cache calls carry one small file per pull request,
job and leg; a push, a schedule and a dispatch never read
it, and GitHub's cache scoping keeps main from reading a pull request's entries. Anything missing or broken runs the step.
"""
import argparse
import fnmatch
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORKFLOW = ".github/workflows/build.yml"
VERSION = "ci-verdict-v1"
MARKER = re.compile(r"^(?P<indent> *)#@ci-verdict (?P<which>look-up|keep)$")
# The deciding code beside SELF (which holds .github/, localgate_scope and ci_trace): an edit of it runs every step again.
MACHINERY = ("tools/ci_when.py", "tools/ci_verdict.py", "tools/ci_workflow.py", "tools/ci_kept.py", "tools/ci_shard.py")
# Steps whose output a later step of the job uses: they never reuse a pass, and every reusable step after them in the job
# also reads what they read, so a change to a producer's inputs runs its consumers.
PRODUCERS = {
    "panel/Build the simulator backend (PANEL_SIM)",
    "os-e2e/The objects the lumilang host tests share are rebuilt when a source changes",
    "os-e2e/The tier-2 renders and OS images the parallel steps share are built",
    "os-e2e/The records build the records drivers share is compiled once",
    "os-e2e-web/The tier-2 render the parallel steps share is built",
    "os-e2e-web/The browser simulator is assembled from the built module",
    "android/A widget's picture is the host renderer's",
}
# A top-level step named like a build (below) is either a producer above or a check read and listed here.
CHECKS = {
    "os-e2e/The LumiLang engine builds with no platform or panel header",
}
BUILD_NAME = re.compile(r"\b(built|builds?|compiled|rebuilt|assembled|shared?)\b", re.I)
# A step that writes the job's state for later steps, or decides only part of itself, never reuses.
WRITES_STATE = re.compile(r"GITHUB_(ENV|OUTPUT|PATH)\b|ci_apt\.sh")
# Files in $RUNNER_TEMP whose content turns the job red at its end (the memory guard, the stop on a red check).
RED_MARKS = ("memguard", "ci9-stop")
EXCLUDED_OPTIONS = ("--performance", "--kept", "--github-output", "--job")


def verdict_directory():
    """Where this job's verdict files live: the runner's per-job temp, never the checkout a step may diff."""
    return Path(os.environ.get("RUNNER_TEMP") or "/tmp") / "ci-verdict"


# --- what a step may reuse (from build.yml, at generation) ---

def gate_line(run):
    """The ci_when command line a script starts with (continuations joined), or None: comments, blank lines and the shard
    check before it are skipped, and a script with a second ci_when call has no single gate."""
    if run.count("tools/ci_when.py") != 1:
        return None
    lines = [line for line in run.split("\n") if line.strip() and not line.strip().startswith("#")]
    lines = [line for line in lines if "tools/ci_shard.py" not in line]
    if not lines or "tools/ci_when.py" not in lines[0]:
        return None
    joined = ""
    for line in lines:
        joined += line.rstrip()
        if not joined.endswith("\\"):
            break
        joined = joined[:-1] + " "
    return joined


def gate_words(line):
    """ci_when's own arguments from its command line: (words before `--` or --check, whole_step); None when unreadable.
    Only the words before ` -- ` are split, since the command after it may open a quote the next lines close."""
    head, cut, _ = line.partition(" -- ")
    try:
        lexer = shlex.shlex(head, posix=True, punctuation_chars=True)   # a `||` inside a quoted step name stays in the name
        lexer.whitespace_split = True
        tokens = list(lexer)
    except ValueError:
        return None
    words = tokens[: next((index for index, token in enumerate(tokens) if token in ("||", "&&", ";", "|", ">")), len(tokens))]
    words = words[words.index("tools/ci_when.py") + 1:] if "tools/ci_when.py" in words else []
    if cut:
        return words, True
    if "--check" in words:
        whole = re.search(r"--check(\s*>\s*/dev/null)?\s*\|\|\s*exit 0\s*$", line) is not None
        return [word for word in words if word != "--check"], whole
    return None


def read_specification(words):
    """{"traced": bool, "paths": [...], "reads": [...]} from ci_when's words, or None when a PATH is a shell variable."""
    specification, skip = {"traced": "--traced" in words, "paths": [], "reads": []}, None
    for word in words:
        if skip:
            if skip == "--reads":
                specification["reads"].append(word)
            skip = None
        elif word in ("--base", "--step", "--kept", "--reads", "--job"):
            skip = word
        elif not word.startswith("-"):
            if "$" in word:
                return None
            specification["paths"].append(word)
    return specification


def classify(job_id, step):
    """(kind, detail): ("reuse", specification), ("producer", specification) or ("no", reason) for one step of a parsed build.yml."""
    run, name = str(step.get("run") or ""), step.get("name") or ""
    line = gate_line(run)
    parsed = gate_words(line) if line else None
    if parsed is None:
        return "no", "no single gate at the top of its script"
    words, whole = parsed
    named = [words[index + 1] for index, word in enumerate(words[:-1]) if word == "--step"]
    specification = read_specification(words)
    full = f"{job_id}/{name}"
    if named != [full] or specification is None:
        return "no", "its gate names another step, several, or a PATH the shell expands"
    if full in PRODUCERS:
        return "producer", specification
    refused = refusal(step, words, whole)
    return ("no", refused) if refused else ("reuse", specification)


def refusal(step, words, whole):
    """Why a step whose gate names it still may not reuse a pass, or ""."""
    if not whole:
        return "its gate decides part of the step"
    excluded = [option for option in EXCLUDED_OPTIONS if option in words]
    if excluded:
        return f"it is {excluded[0]}"
    if step.get("id") or step.get("continue-on-error") or WRITES_STATE.search(str(step.get("run") or "")):
        return "it writes state later steps read, or may fail green"
    return ""


def plan(doc):
    """{job: {"steps": [names that may reuse], "after": {name: [producers before it]}, "producers": {name: specification}}}, and
    the problems: a build-named top-level step classified as neither producer nor check."""
    import ci_workflow
    out, problems = {}, []
    for job_id, job in (doc.get("jobs") or {}).items():
        reusable, after, producers, seen = [], {}, {}, []
        for top in ci_workflow.blocks(job):
            for step in top.get("parallel", [top]):
                kind, detail = classify(job_id, step)
                full = f"{job_id}/{step.get('name')}"
                if kind == "producer":
                    producers[full], _ = detail, seen.append(full)
                elif kind == "reuse":
                    if "parallel" not in top and BUILD_NAME.search(step.get("name", "")) and full not in CHECKS:
                        problems.append(f"{full}: a step named like a build is listed in ci_verdict.py's PRODUCERS or CHECKS")
                    reusable.append(step["name"])
                    after[step["name"]] = list(seen)
        if reusable:
            out[job_id] = {"steps": reusable, "after": after, "producers": producers}
    return out, problems


def look_up_block(indent, job_id, job_plan, when):
    """The look-up step's text: .github/actions/verdict-look-up with this job's reusable steps and producers."""
    lines = [json.dumps({"producer": name, **specification}, sort_keys=True) for name, specification in sorted(job_plan["producers"].items())]
    lines += [json.dumps({"step": name, "after": job_plan["after"][name]}, sort_keys=True) for name in job_plan["steps"]]
    listed = "".join(f"{indent}      {line}\n" for line in lines)
    return (f"{indent}- name: This pull request's earlier passes are looked up (CI-61)\n"
            f"{indent}  with:\n"
            f"{indent}    job: {job_id}\n"
            f"{indent}    matrix: ${{{{ toJSON(matrix) }}}}\n"
            f"{indent}    check-run: ${{{{ job.check_run_id }}}}\n"
            f"{indent}    steps: |\n{listed}"
            f"{indent}  id: verdict\n"
            f"{indent}  timeout-minutes: 3\n"
            f"{indent}  if: {'${{ ' + when + ' }}' if when.startswith('!') else when}\n"
            f"{indent}  uses: ./.github/actions/verdict-look-up\n")


def keep_block(indent, job_id, when):
    """The keep step's text: it runs where the checkout did, and keeps nothing unless the job's status is success. The
    job id, quoted, names and ends the step, so no two jobs' copies, nor the step after them, read as pasted code."""
    return (f"{indent}- name: \"This run's passes of {job_id} are kept for the next head (CI-61)\"\n"
            f"{indent}  timeout-minutes: 3\n"
            f"{indent}  if: {'${{ ' + when + ' }}' if when.startswith('!') else when}\n"
            f"{indent}  uses: ./.github/actions/verdict-keep\n"
            f"{indent}  with:\n"
            f"{indent}    status: ${{{{ job.status }}}}\n"
            f"{indent}    job: \"{job_id}\"\n")


def checkout_condition(job):
    """The job's checkout `if:`, bracketed, so the verdict steps run where the checkout did and carry its check group."""
    import ci_workflow
    for step in ci_workflow.steps(job):
        if str(step.get("uses", "")).startswith("actions/checkout@"):
            condition = str(step.get("if") or "")
            return condition if "cancelled()" in condition else f"({condition}) && !cancelled()" if condition else "!cancelled()"
    raise ValueError("a job with #@ci-verdict checks out the tree first")


def job_at(lines, index):
    """The id of the job whose text holds line `index` of build.yml."""
    for line in reversed(lines[:index]):
        found = re.match(r"^  ([A-Za-z0-9_-]+):\s*$", line)
        if found:
            return found.group(1)
    raise ValueError(f"line {index + 1} is in no job")


def expand(text):
    """build.yml's text with each marker replaced by its steps; ValueError on a marker in a job with no reusable step,
    a job with one marker and not the other, an `id` the steps would clash with, or an unclassified build-named step."""
    if "#@ci-verdict" not in text:
        return text
    import ci_workflow
    doc = ci_workflow.parse(text)
    jobs, problems = plan(doc)
    if problems:
        raise ValueError("; ".join(problems))
    lines, out, marked = text.split("\n"), [], {}
    for index, line in enumerate(lines):
        found = MARKER.match(line)
        if not found:
            out.append(line)
            continue
        job_id = job_at(lines, index)
        marked.setdefault(job_id, []).append(found.group("which"))
        if job_id not in jobs:
            raise ValueError(f"#@ci-verdict in job {job_id}, which has no step that may reuse a pass: remove the marker")
        ids = {step.get("id") for step in ci_workflow.steps(doc["jobs"][job_id])}
        if "verdict" in ids:
            raise ValueError(f"job {job_id} already has a step id verdict")
        when = checkout_condition(doc["jobs"][job_id])
        block = look_up_block(found.group("indent"), job_id, jobs[job_id], when) if found.group("which") == "look-up" else keep_block(found.group("indent"), job_id, when)
        out.append(block.rstrip("\n"))
    for job_id, which in marked.items():
        if sorted(which) != ["keep", "look-up"]:
            raise ValueError(f"job {job_id} needs one `#@ci-verdict look-up` after its checkout and one `#@ci-verdict keep` at its end")
    return "\n".join(out)


# --- the runtime: context, digest, look-up, pending passes, collect ---

def job_text(job_id, root=ROOT):
    """The lines of build.yml (as checked out, HEAD) that make job `job_id`: header to the next job; needs no PyYAML."""
    lines = Path(root, WORKFLOW).read_text().split("\n")
    start = lines.index(f"  {job_id}:")
    end = next((index for index in range(start + 1, len(lines)) if re.match(r"^  [A-Za-z0-9_-]+:\s*$|^\S", lines[index])), len(lines))
    return "\n".join(lines[start:end])


def fingerprint():
    """What the runner is made of beside the checkout: its packages, OS release, image and IDF versions."""
    parts = []
    for command in (["dpkg-query", "-W", "-f", "${Package}=${Version}\n"], ["uname", "-m"], [sys.executable, "--version"]):
        try:
            done = subprocess.run(command, capture_output=True, text=True, timeout=60)
            parts.append(done.stdout if done.returncode == 0 else f"{command[0]}: exit {done.returncode}")
        except (OSError, subprocess.SubprocessError):
            parts.append(f"{command[0]}: absent")
    for path in ("/etc/os-release", os.path.join(os.environ.get("IDF_PATH", "/nonexistent"), "version.txt")):
        try:
            parts.append(Path(path).read_text())
        except OSError:
            parts.append(f"{path}: absent")
    parts += [f"{name}={os.environ.get(name, '')}" for name in ("ImageOS", "ImageVersion", "RUNNER_OS", "RUNNER_ARCH", "IDF_PATH")]
    return hashlib.sha256("\n".join(parts).encode()).hexdigest()


def pull_number():
    """The pull request's number from the event, or None."""
    try:
        return int(json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text())["pull_request"]["number"])
    except (KeyError, OSError, ValueError, TypeError):
        return None


def prepare(job_id):
    """Write the context ci_when reads, and the cache prefix for the restore and save steps; nothing off a pull request."""
    number = pull_number()
    if os.environ.get("GITHUB_EVENT_NAME") != "pull_request" or number is None:
        print("ci_verdict: not a pull request event, so no earlier pass is read and every step runs")
        return 0
    listed = [json.loads(line) for line in os.environ.get("CI_VERDICT_STEPS", "").splitlines() if line.strip()]
    matrix = os.environ.get("CI_VERDICT_MATRIX", "null")
    server, repository, run = (os.environ.get(name, "") for name in ("GITHUB_SERVER_URL", "GITHUB_REPOSITORY", "GITHUB_RUN_ID"))
    run_url = f"{server}/{repository}/actions/runs/{run}"
    check_run = os.environ.get("CI_VERDICT_CHECK_RUN", "")
    matrix_hash = hashlib.sha256(matrix.encode()).hexdigest()[:12]
    prefix = f"{VERSION}-{job_id}-{matrix_hash}-pr{number}-"
    context = {
        "job": job_id, "prefix": prefix, "matrix": matrix, "runner": fingerprint(), "run": run_url,
        "job_url": f"{run_url}/job/{check_run}" if check_run else f"{run_url}/attempts/{os.environ.get('GITHUB_RUN_ATTEMPT', '1')}",
        "steps": {item["step"]: item["after"] for item in listed if "step" in item},
        "producers": {item["producer"]: {key: item[key] for key in ("traced", "paths", "reads")} for item in listed if "producer" in item},
    }
    verdict_directory().mkdir(parents=True, exist_ok=True)
    (verdict_directory() / "context.json").write_text(json.dumps(context, sort_keys=True))
    with open(os.environ.get("GITHUB_OUTPUT", os.devnull), "a") as output:
        output.write(f"prefix={prefix}\n")
    print(f"ci_verdict: {len(context['steps'])} steps of {job_id} may reuse a pass kept under {prefix}*")
    return 0


def pattern(read, prefix=False):
    """localgate_scope.touches as a regex: a "/" end or `prefix` is a prefix, a `*` an fnmatch, else a path or its tree."""
    if prefix or read.endswith("/"):
        return re.escape(read) + ".*"
    if "*" in read:
        return fnmatch.translate(read).replace("\\Z", "")
    return re.escape(read) + "(/.*)?"


def matcher(reads, prefix=False):
    """One compiled regex whose fullmatch is any of `reads` touching a path; never matches when `reads` is empty."""
    return re.compile("|".join(f"(?:{pattern(read, prefix)})" for read in reads) or "(?!)", re.S)


def predicate(step, specification):
    """Whether a path is one the step reads, as ci_when decides it: its traced reads or its PATH prefixes, --reads lists too."""
    import ci_when
    if specification.get("traced"):
        import localgate_scope
        job, _, name = step.partition("/")
        _, reads, ignore = localgate_scope.STEPS[job, name]
        hit, skip = matcher([*reads, *ci_when.pointers(reads)]), matcher(ignore)
        return lambda path: hit.fullmatch(path) is not None and skip.fullmatch(path) is None
    paths = list(specification.get("paths", []))
    for listing in specification.get("reads", []):
        paths.append(listing)
        paths += [line.partition("#")[0].strip() for line in Path(listing).read_text().splitlines() if line.partition("#")[0].strip()]
    hit = matcher(paths + ci_when.pointers(paths), prefix=True)
    return lambda path: hit.fullmatch(path) is not None


def tree_listing(revision):
    """[(path, line)] of every entry in revision's tree; RuntimeError when git cannot read it."""
    shown = subprocess.run(["git", "ls-tree", "-r", "--full-tree", revision], capture_output=True, text=True)
    if shown.returncode:
        raise RuntimeError(f"git ls-tree {revision}: {shown.stderr.strip()}")
    return [(line.partition("\t")[2], line) for line in shown.stdout.splitlines()]


def digest(step, specification, base, context):
    """(sha256, parts) a pass of `step` is kept under. Parts: "job" (version, step, its job's build.yml text), "runner" (the
    matrix leg and the runner), "head" and "base" (the tree entries there of what it, each producer before it, the gate
    (SELF) and the gate's tools read); the sha256 is over the parts, which say what changed on a miss."""
    import localgate_scope
    tests = [predicate(step, specification)] + [predicate(name, context["producers"][name]) for name in context["steps"][step.partition("/")[2]]]
    always = matcher(localgate_scope.SELF)

    def wanted(path):
        return path in MACHINERY or always.fullmatch(path) is not None or any(test(path) for test in tests)

    def sha(*texts):
        return hashlib.sha256("\0".join(texts).encode()).hexdigest()

    parts = {"job": sha(VERSION, step, job_text(step.partition("/")[0])),
             "runner": sha(json.dumps({key: context[key] for key in ("matrix", "runner")}, sort_keys=True))}
    for name, revision in (("head", "HEAD"), ("base", base)):
        parts[name] = sha(*(line for path, line in tree_listing(revision) if wanted(path))) if revision else sha("")
    return sha(*(parts[name] for name in sorted(parts))), parts


def reusable(step):
    """The context when `step` may reuse a pass in this job, else None: a pull request, a look-up step that ran, and the
    step listed there."""
    if os.environ.get("GITHUB_EVENT_NAME") != "pull_request":
        return None
    try:
        context = json.loads((verdict_directory() / "context.json").read_text())
    except (OSError, ValueError):
        return None
    job, _, name = step.partition("/")
    return context if context.get("job") == job and name in context.get("steps", {}) else None


def kept_path():
    """The one file the look-up restores and the keep step saves: actions/cache finds an entry only under the path it was saved from."""
    return verdict_directory() / "kept" / "bundle.json"


def pending_path(step):
    return verdict_directory() / "pending" / (hashlib.sha256(step.encode()).hexdigest()[:24] + ".json")


def reused(step, specification, base):
    """Why `step` need not run (its last pass on these inputs, with links), or ""; when it must run, its digest is noted
    as pending, kept by the keep step only if the whole job passes. Any error answers "" and notes nothing."""
    try:
        context = reusable(step)
        if context is None:
            return ""
        current, parts = digest(step, specification, base, context)
        try:
            kept = json.loads(kept_path().read_text())["steps"].get(step)
        except (OSError, ValueError, KeyError, AttributeError):
            kept = None
        if kept and kept.get("digest") == current:
            return (f"it passed on these exact inputs in {kept.get('run')} (job {kept.get('job')}, merge {str(kept.get('merge'))[:10]}),"
                    f" and nothing it, a producer before it or the gate reads has changed since")
        if kept:
            changed = [name for name in sorted(parts) if (kept.get("parts") or {}).get(name) != parts[name]]
            print(f"ci_verdict: {step} runs: since its pass in {kept.get('run')}, {', '.join(changed) or 'the digest'} changed", file=sys.stderr)
        merge = subprocess.run(["git", "rev-parse", "HEAD"], capture_output=True, text=True, check=True).stdout.strip()
        record = {"step": step, "digest": current, "parts": parts, "run": context["run"], "job": context["job_url"], "merge": merge}
        pending_path(step).parent.mkdir(parents=True, exist_ok=True)
        pending_path(step).write_text(json.dumps(record, sort_keys=True))
        return ""
    except Exception as error:   # noqa: BLE001 - whatever broke, the step runs
        print(f"ci_verdict: the reuse look-up failed ({type(error).__name__}: {error}), so {step} runs", file=sys.stderr)
        return ""


def collect(job_id, status):
    """The restored passes with this run's pending ones over them, written over kept/bundle.json; save=true when any is new.
    A job whose status is not success, or that the memory guard or the stop marked red, keeps nothing."""
    if status != "success":
        print(f"ci_verdict: the job's status is {status or 'unknown'}, so nothing is kept")
        return 0
    try:
        context = json.loads((verdict_directory() / "context.json").read_text())
    except (OSError, ValueError):
        context = {}
    if context.get("job") != job_id:
        print(f"ci_verdict: no context of job {job_id}, so nothing is kept")
        return 0
    marked = [name for name in RED_MARKS if (verdict_directory().parent / name).is_file() and (verdict_directory().parent / name).stat().st_size]
    if marked:
        print(f"ci_verdict: $RUNNER_TEMP/{marked[0]} marks this job red, so nothing is kept")
        return 0
    try:
        kept = json.loads(kept_path().read_text()).get("steps", {})
    except (OSError, ValueError, AttributeError):
        kept = {}
    fresh = {}
    for path in sorted((verdict_directory() / "pending").glob("*.json")):
        record = json.loads(path.read_text())
        fresh[record["step"]] = record
    listed = {f"{context['job']}/{name}" for name in context["steps"]}
    steps = {name: record for name, record in {**kept, **fresh}.items() if name in listed}
    kept_path().parent.mkdir(parents=True, exist_ok=True)
    kept_path().write_text(json.dumps({"version": VERSION, "steps": steps}, sort_keys=True, indent=0))
    with open(os.environ.get("GITHUB_OUTPUT", os.devnull), "a") as output:
        output.write(f"save={'true' if fresh else 'false'}\nprefix={context['prefix']}\n")
    print(f"ci_verdict: {len(fresh)} passes of this run kept, {len(steps) - len(fresh)} earlier ones carried, for the next head")
    return 0


def plan_cases():
    """The failures of what may reuse, the producer rule and the marker expansion, on a sample build.yml."""
    failures = []
    flow = ("jobs:\n  j:\n    steps:\n      - uses: actions/checkout@v4\n"
            "      - name: Build the thing\n        run: |\n          python3 tools/ci_when.py --step 'j/Build the thing' src/ -- make\n"
            "      - name: c\n        run: |\n          python3 tools/ci_shard.py --step 'j/c' --check || exit 0\n"
            "          python3 tools/ci_when.py --base \"$CI_PR_BASE\" --step 'j/c' --traced --check || exit 0\n          true\n"
            "      - name: part\n        run: |\n          python3 tools/ci_when.py --step 'j/part' x/ --check > /dev/null && all=1\n"
            "      - name: perf\n        run: python3 tools/ci_when.py --performance --step 'j/perf' x/ -- true\n"
            "      - name: apt\n        run: |\n          python3 tools/ci_when.py --step 'j/apt' x/ --check || exit 0\n          tools/ci_apt.sh gperf\n"
            "      - name: two\n        run: |\n          python3 tools/ci_when.py --step 'j/two' x/ -- a\n          python3 tools/ci_when.py y/ -- b\n"
            "      - parallel:\n          - name: d\n            run: python3 tools/ci_when.py --step 'j/d' d/ $X/ -- true\n")
    import ci_workflow
    doc = ci_workflow.parse(flow)
    jobs, problems = plan(doc)
    if [name for name in jobs.get("j", {}).get("steps", []) if name != "Build the thing"] != ["c"]:
        failures.append(f"only a whole-step gate with nothing excluded may reuse, got {jobs.get('j', {}).get('steps')}")
    if not any(problem.startswith("j/Build the thing:") for problem in problems):
        failures.append("a reusable top-level step named like a build and in neither list is refused")
    global PRODUCERS
    saved_producers = PRODUCERS
    PRODUCERS = PRODUCERS | {"j/Build the thing"}
    try:
        jobs, problems = plan(ci_workflow.parse(flow))
        if problems or jobs["j"]["steps"] != ["c"] or jobs["j"]["after"]["c"] != ["j/Build the thing"] or "j/Build the thing" not in jobs["j"]["producers"]:
            failures.append("a listed producer never reuses, and a reusable step after it also reads what it reads")
        failures += expand_cases(flow)
    finally:
        PRODUCERS = saved_producers
    return failures


def expand_cases(flow):
    """The failures of the marker expansion on a sample build.yml whose job has one reusable step after a producer."""
    import ci_workflow
    failures = []
    marked = flow.replace("    steps:\n", "    steps:\n      #@ci-verdict look-up\n", 1) + "      #@ci-verdict keep\n"
    text = expand(marked)
    if "actions/verdict-look-up" not in text or "actions/verdict-keep" not in text or '"step": "c"' not in text:
        failures.append("the markers expand into the look-up and keep steps, listing the reusable step")
    if text.count("status: ${{ job.status }}") != 1:
        failures.append("the keep step hands the job's status over, so only a job that passed keeps its passes")
    ci_workflow.parse(text)
    for broken, why in ((marked.replace("      #@ci-verdict keep\n", ""), "a job with one marker is refused"),
                        (marked.replace("  j:\n", "  k:\n    steps: []\n  j:\n").replace("    steps: []\n", "    steps: []\n      #@ci-verdict keep\n"),
                         "a marker in a job with no reusable step is refused")):
        try:
            expand(broken)
            failures.append(why)
        except ValueError:
            pass
    return failures


def runtime_cases():
    """The failures of the look-up and the pending pass, then collect's, against this checkout."""
    import tempfile
    failures = []
    with tempfile.TemporaryDirectory(prefix="ci-verdict-") as scratch:
        environment = dict(os.environ)
        try:
            os.environ.update({"RUNNER_TEMP": scratch, "GITHUB_EVENT_NAME": "pull_request"})
            verdict_directory().mkdir(parents=True)
            step = "logic/Plugin logic"
            context = {"job": "logic", "matrix": "null", "runner": "r", "run": "R", "job_url": "J", "steps": {"Plugin logic": []}, "producers": {}}
            (verdict_directory() / "context.json").write_text(json.dumps(context))
            specification = {"traced": True, "paths": [], "reads": []}
            if reused(step, specification, "") or not pending_path(step).exists():
                failures.append("with nothing kept the step runs and its digest is noted as pending")
            record = json.loads(pending_path(step).read_text())
            kept_path().parent.mkdir()
            kept_path().write_text(json.dumps({"steps": {step: record}}))
            if "passed on these exact inputs in R" not in reused(step, specification, ""):
                failures.append("a kept pass with the same digest is reused, naming its run")
            os.environ["GITHUB_EVENT_NAME"] = "push"
            if reused(step, specification, ""):
                failures.append("a push never reads a kept pass")
            os.environ["GITHUB_EVENT_NAME"] = "pull_request"
            (verdict_directory() / "context.json").unlink()
            if reused(step, specification, ""):
                failures.append("no context (the look-up step did not run) runs the step")
            (verdict_directory() / "context.json").write_text(json.dumps(context))
            record["digest"] = "0" * 64
            kept_path().write_text(json.dumps({"steps": {step: record}}))
            if reused(step, specification, ""):
                failures.append("a kept pass with another digest (a read changed) runs the step")
            kept_path().write_text("{not json")
            if reused(step, specification, ""):
                failures.append("an unreadable restored file (a failed cache) runs the step")
            producer = "logic/Plugin boundaries"
            context["producers"] = {producer: {"traced": False, "paths": ["tools/ci_verdict.py"], "reads": []}}
            alone = digest(step, specification, "", {**context, "steps": {"Plugin logic": []}})[0]
            following = digest(step, specification, "", {**context, "steps": {"Plugin logic": [producer]}})[0]
            context["producers"][producer]["paths"] = ["README.md"]
            moved = digest(step, specification, "", {**context, "steps": {"Plugin logic": [producer]}})[0]
            if alone == following and following == moved:
                failures.append("a producer's reads enter its consumers' digest")
            failures += collect_cases(scratch, step, context)
        finally:
            os.environ.clear()
            os.environ.update(environment)
    return failures


def collect_cases(scratch, step, context):
    """The failures of collect, with this run's pass of `step` pending and two earlier passes kept."""
    failures = []
    context.update(prefix="P-", steps={"Plugin logic": []}, producers={})
    (verdict_directory() / "context.json").write_text(json.dumps(context))
    kept_path().write_text(json.dumps({"steps": {"logic/Gone": {}, "logic/Plugin boundaries": {}}}))
    os.environ["GITHUB_OUTPUT"] = str(Path(scratch, "output"))
    Path(scratch, "output").write_text("")
    earlier = kept_path().read_text()
    collect("logic", "failure")
    if kept_path().read_text() != earlier or "save=true" in Path(scratch, "output").read_text():
        failures.append("a job whose status is failure keeps nothing")
    collect("logic", "success")
    saved = json.loads(kept_path().read_text())["steps"]
    if list(saved) != [step] or "save=true\nprefix=P-" not in Path(scratch, "output").read_text():
        failures.append(f"collect keeps this run's passes of listed steps only and names the prefix, got {list(saved)}")
    Path(scratch, "output").write_text("")
    kept_path().write_text(earlier)
    Path(scratch, "memguard").write_text("a step ran out of memory")
    collect("logic", "success")
    if kept_path().read_text() != earlier or "save=true" in Path(scratch, "output").read_text():
        failures.append("a job the memory guard marked red keeps nothing")
    return failures


def selftest():
    failures = plan_cases() + runtime_cases()
    print("ci_verdict selftest:", "ok" if not failures else "; ".join(failures))
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("prepare").add_argument("--job", required=True)
    collecting = commands.add_parser("collect")
    collecting.add_argument("--job", required=True)
    collecting.add_argument("--status", required=True)
    commands.add_parser("steps").add_argument("--job")
    commands.add_parser("selftest")
    args = parser.parse_args()
    sys.path.insert(0, str(ROOT / "tools"))
    if args.command == "selftest":
        return selftest()
    if args.command == "prepare":
        return prepare(args.job)
    if args.command == "collect":
        return collect(args.job, args.status)
    import ci_workflow
    jobs, problems = plan(ci_workflow.load())
    for job_id, job_plan in jobs.items():
        if args.job in (None, job_id):
            for name in job_plan["steps"]:
                print(f"{job_id}/{name}" + (f"  (after {', '.join(job_plan['after'][name])})" if job_plan["after"][name] else ""))
    print("\n".join(problems), file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
