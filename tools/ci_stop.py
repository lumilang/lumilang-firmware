#!/usr/bin/env python3
"""ci_stop - what CI does once something is red: the OS job stops for logic or validate, and each gate job names its red steps.

    nohup python3 tools/ci_stop.py watch >/dev/null 2>&1 &    from a step; returns at once
    python3 tools/ci_stop.py red       the last step of the RUN_ALL jobs: one ::error:: line per red step of this job, exit 1
    python3 tools/ci_stop.py check     exit 1 naming each step that breaks a rule below
    python3 tools/ci_stop.py selftest

The OS job no longer waits for those two jobs. `watch` polls this run attempt's jobs ($JOBS_URL,
$GH_TOKEN) and, when either ends failed, cancelled or timed out, writes the reason to
$RUNNER_TEMP/ci9-stop and from then on kills every `run:` step the runner starts, so each fails at
once, first printing `cancelled because <job> failed first (CI-9 stop)` into that step's log. A step
whose script names `ci-trees`, `ci9-stop` or `ci_stop.py red` (taking back and parking the build trees,
the reports) is left to run. A job that ends first is untouched: its result is its own.

GitHub skips a step whose `if:` names no status function once an earlier step failed, so in the RUN_ALL
jobs every step but the OS jobs' gate names one (`!cancelled()` for a check), and the last step runs `red`
under `failure()`: it reads this run attempt's jobs (JOBS, $GH_TOKEN), takes the one on $RUNNER_NAME and names each red step;
the steps that started after a CI-9 stop are counted, not named. It exits 1 whatever it could read. In the OS jobs a
step runs at most one test (TEST) outside `tools/ci_par.py`, whose `-j 1` runs each whatever an earlier one did; every
step of build.yml has a `timeout-minutes` no longer than its job's, so a hang ends in its own step. @req CI-49
"""
import datetime
import json
import os
import re
import signal
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

import ci_workflow

LOGIC, VALIDATE = "probe logic and board data", "lumilang documents"
FAILED = {"failure", "cancelled", "timed_out"}
SPARE = ("ci-trees", "ci9-stop", "ci_stop.py red")
OS_JOBS = ("os-e2e", "os-e2e-web")
RUN_ALL = OS_JOBS + ("logic", "validate")
# A command that is a test: a script named test_*, or one given `check` or `selftest`; `ci_when.py ... -- CMD` runs CMD.
TEST = re.compile(r"^(?:\[[^]]*\] *\|\| *)?(?:\w+=\S* +)*(?:python3|node|bash)(?: +-\w+)* +(\S+)(?: +(\S+))?")
STATUS = re.compile(r"\b(?:success|failure|always|cancelled)\(\)")
JOBS = "{GITHUB_API_URL}/repos/{GITHUB_REPOSITORY}/actions/runs/{GITHUB_RUN_ID}/attempts/{GITHUB_RUN_ATTEMPT}/jobs?per_page=100"
GROUP = "Parallel group"   # the block's own row in the jobs API; its members are rows of their own


def verdict(jobs):
    """The reason to stop, or None while both are running or passed."""
    bad = [f"{j['name']}: {j['conclusion']}" for j in jobs
           if str(j.get("name")).split(":")[0] in (LOGIC, VALIDATE) and j.get("conclusion") in FAILED]   # both run as parts (CI-23)
    return ", ".join(sorted(bad)) or None


def announcement(why):
    """The log line a killed step would otherwise lack: only 'exit code 137' shows there."""
    names = " and ".join(sorted({part.split(":")[0] for part in why.split(", ")}))
    return f"::error::cancelled because {names} failed first (CI-9 stop)\n"


def announce(table, victim_pids, text):
    """Write text to the stdout of each stopped step's own script, once; a closed or full pipe is not an error."""
    for pid in victim_pids:
        if table[pid][1] in ("bash", "sh") and table.get(table[pid][0], (0, "", []))[1].startswith("Runner.Worker"):
            try:
                with open(os.open(f"/proc/{pid}/fd/1", os.O_WRONLY | os.O_NONBLOCK), "w") as out:
                    out.write(text)
            except OSError:
                pass


def procs(root="/proc"):
    """{pid: (ppid, comm, argv)} for every process visible here."""
    out = {}
    for d in os.listdir(root):
        if not d.isdigit():
            continue
        try:
            stat = open(f"{root}/{d}/stat").read()
            argv = open(f"{root}/{d}/cmdline", "rb").read().decode(errors="replace").split("\0")
        except OSError:
            continue
        comm = stat[stat.index("(") + 1:stat.rindex(")")]
        out[int(d)] = (int(stat[stat.rindex(")") + 2:].split()[1]), comm, [a for a in argv if a])
    return out


def subtree(table, pid):
    kids, todo = [], [pid]
    while todo:
        p = todo.pop()
        kids.append(p)
        todo += [c for c, (pp, _, _) in table.items() if pp == p]
    return kids


def victims(table, temp, read=lambda p: open(p).read()):
    """Every process under a `run:` step's script in `temp` that does not name SPARE."""
    def script(p):
        return next((a for a in table[p][2] if a.startswith(temp + "/") and a.endswith(".sh")), None)

    out = []
    for w in [p for p, (_, comm, _) in table.items() if comm.startswith("Runner.Worker")]:
        for p in subtree(table, w):
            s = script(p)
            if not s or script(table[p][0]):
                continue
            try:
                if any(m in read(s) for m in SPARE):
                    continue
            except OSError:
                pass
            out += subtree(table, p)
    return sorted(set(out))


def poll(url=None):
    request = urllib.request.Request(url or os.environ["JOBS_URL"], headers={
        "Authorization": f"Bearer {os.environ['GH_TOKEN']}", "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(request, timeout=20) as reply:
        return json.load(reply)["jobs"]


def watch():
    temp = os.environ["RUNNER_TEMP"]
    why = None
    while why is None:
        time.sleep(15)
        try:
            why = verdict(poll())
        except Exception:   # a blip in the API is not a reason to stop or to give up
            continue
    with open(f"{temp}/ci9-stop", "w") as f:
        f.write(f"CI-9: {why}, so this job stopped its remaining work; this commit is red either way. "
                "Fix that job and re-run failed jobs, which re-runs this one too.\n")
    told = set()
    while True:
        table = procs()
        found = victims(table, temp)
        announce(table, [pid for pid in found if pid not in told], announcement(why))
        told.update(found)
        for pid in found:
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
        time.sleep(1)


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
    out = [f"{job_id}/{ci_workflow.step_key(step)}: its `if:` names no status function, so a red step before it skips it"
           for step in steps if step.get("id") != "gate" and step.get("if") is not False
           and not STATUS.search(str(step.get("if", "")))]
    out += [f"{job_id}/{ci_workflow.step_key(step)}: {tests(step.get('run'))} tests one after another, so a red one hides "
            "the rest: run them through `python3 tools/ci_par.py -j 1`" for step in steps
            if job_id in OS_JOBS and tests(step.get("run")) > 1]
    last = steps[-1] if steps else {}
    if "ci_stop.py red" not in str(last.get("run", "")) or "failure()" not in str(last.get("if", "")):
        out.append(f"{job_id}: its last step does not run `python3 tools/ci_stop.py red` under `failure()`")
    return out


def findings(workflow):
    """run_all_findings for each RUN_ALL job, then each step of any job with no timeout of its own within its job's."""
    out = [finding for job_id in RUN_ALL for finding in run_all_findings(job_id, ci_workflow.steps(workflow["jobs"][job_id]))]
    for job_id, job in (workflow.get("jobs") or {}).items():
        out += [f"{job_id}/{ci_workflow.step_key(step)}: no `timeout-minutes` at most its job's {job.get('timeout-minutes')}"
                for step in ci_workflow.steps(job)
                if not 0 < (step.get("timeout-minutes") or 0) <= (job.get("timeout-minutes") or 360)]
    return out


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
             16: (1, "python3", ["python3", "tools/ci_stop.py", "watch"])}
    body = {f"{t}/a.sh": "python3 x.py", f"{t}/park.sh": 't="$GITHUB_WORKSPACE/../../ci-trees/os"'}
    v = victims(table, t, read=body.__getitem__)
    check("a running step and all it started are stopped", v == [11, 12, 13])
    check("the park step, an action, the runner and the watcher are not", not {1, 9, 10, 14, 15, 16} & set(v))
    check("the line names the job that failed first", announcement(f"{LOGIC}: failure") ==
          f"::error::cancelled because {LOGIC} failed first (CI-9 stop)\n")
    step = subprocess.Popen(["bash", "-c", "sleep 30"], stdout=subprocess.PIPE)
    wall = {1: (0, "Runner.Worker", []), step.pid: (1, "bash", [])}
    announce(wall, [step.pid], announcement(f"{LOGIC}: failure"))
    got = os.read(step.stdout.fileno(), 200).decode()
    step.kill()
    check("the stopped step's own stdout receives the line", "failed first (CI-9 stop)" in got)
    selftest_red(check)
    return 0 if ok else 1


def selftest_red(check):
    """A red early step, held against the rule GitHub applies to the steps after it, and named at the end."""
    def job_with(condition, last="python3 tools/ci_stop.py red", run="true", minutes=5):
        steps = [{"id": "gate", "run": "true"}, {"name": "red first", "if": "steps.gate.outputs.run == 'true' && !cancelled()", "run": "exit 1"},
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
          findings(job_with("!cancelled()", last="true"))[-1] == "validate: its last step does not run `python3 tools/ci_stop.py red` under `failure()`")
    serial = "python3 tools/ci_when.py --step x --check || exit 0\npython3 a/test_one.py   # why\nHOST=1 python3 b/test_two.py"
    check("two tests one per line, a check and a selftest joined by &&, or a test behind ci_when's -- are named in the OS jobs only",
          [finding.split(":")[0] for finding in findings(job_with("!cancelled()", run=serial))] == ["os-e2e/later", "os-e2e-web/later"]
          and tests("python3 t.py selftest && python3 t.py check") == 2
          and tests("python3 tools/ci_when.py --step x -- python3 c/test_three.py\nnode d/test_four.js") == 2)
    check("tests run through ci_par, a build and a gate are not",
          not findings(job_with("!cancelled()", run="python3 lumilang/render_harness/build.py\npython3 tools/ci_par.py -j 1 "
                                "'python3 a/test_one.py' \\\n  'python3 b/test_two.py'")))
    check("a step with no timeout, or one past its job's, is named in any job",
          len(findings(job_with("!cancelled()", minutes=None))) == 5 * len(RUN_ALL)
          and findings(job_with("!cancelled()", minutes=11))[0] == "os-e2e/true: no `timeout-minutes` at most its job's 10")
    try:
        real = findings(ci_workflow.load())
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


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "watch":
        sys.exit(watch())
    if cmd == "red":
        sys.exit(red())
    if cmd == "check":
        found = findings(ci_workflow.load())
        print("\n".join(found) or f"ci_stop check: every step of {', '.join(RUN_ALL)} runs after a red one, and each job ends "
              f"naming them; no step of {', '.join(OS_JOBS)} hides a test behind a red one; every step has its timeout")
        sys.exit(1 if found else 0)
    if cmd == "selftest":
        sys.exit(selftest())
    print(__doc__)
    sys.exit(0 if cmd in ("-h", "--help") else 2)
