#!/usr/bin/env python3
"""ci_stop_watch - the CI-9 stop: a heavy job stops its remaining steps once a required check is red. Standard library only.

    nohup python3 tools/ci_stop_watch.py >/dev/null 2>&1 &    from a step (.github/actions/stop-on-red); returns at once

It polls this run attempt's jobs ($JOBS_URL, $GH_TOKEN). On a pull request it stops at the first red step (or stepless red job) of
a job a required check reads (REQUIRED, AWAITED), unless that step is this job's own: the red job runs on and names every red step. A panel
leg stops only for logic or validate (PANEL_STOPS), as build.yml states: its size figures are its own result, and a red probe, OS shard
or sibling leg (a chip's budget step) must not cost the other chips theirs.
Elsewhere only the OS jobs watch (LEGACY_JOBS), and only for logic or validate ending failed, cancelled or timed out: main's panel legs
publish the size figures every pull request compares with, so they always run to the end.
Once it stops, it writes the reason to $RUNNER_TEMP/ci9-stop and from then on kills every `run:` step the runner starts, so each
fails at once, first printing `cancelled because <job> failed first (CI-9 stop)` into that step's log; a step too short for that
sweep is failed before its first line by tools/ci_stop_guard.sh, which the action sets as BASH_ENV. A step whose script names
`ci-trees`, `ci9-stop` or `ci_stop.py red` (taking back and parking the build trees, the reports) is left to run. A job that ends
first is untouched: its result is its own. Its tests and the workflow rules around it are ci_stop's selftest and check. @req CI-9
"""
import json
import os
import signal
import sys
import time
import urllib.request

LOGIC, VALIDATE = "probe logic and board data", "lumilang documents"
# The ruleset's required contexts (rules API, branch main), and the job a required one awaits: their parts and shards share the root.
REQUIRED = ("probe (esp32)", "probe (esp32s3)", "panel app (esp32s3)", LOGIC, VALIDATE, "the OS, booted on a host")
AWAITED = ("panel kernels on QEMU",)
LEGACY_JOBS = ("os-e2e", "os-e2e-web")   # off a pull request, these alone stop, for logic or validate; never panel (CI-52)
POLL_SECONDS = 30   # the token's 5,000 reads an hour are shared by every job of every run
FAILED = {"failure", "cancelled", "timed_out"}
SPARE = ("ci-trees", "ci9-stop", "ci_stop.py red")
PANEL_STOPS = (LOGIC, VALIDATE)   # the only jobs a panel leg stops for on a pull request (CAP-9)
GROUP = "Parallel group"   # the block's own row in the jobs API; its members are rows of their own


def verdict(jobs):
    """The reason to stop, or None while both are running or passed."""
    bad = [f"{j['name']}: {j['conclusion']}" for j in jobs
           if str(j.get("name")).split(":")[0] in (LOGIC, VALIDATE) and j.get("conclusion") in FAILED]   # both run as parts (CI-23)
    return ", ".join(sorted(bad)) or None


def feeds_required(name):
    """Whether a job's name is a required context, or a part, shard or awaited job of one."""
    root = str(name).split(":")[0]
    return root in REQUIRED or root in AWAITED


def first_red(jobs):
    """(when, job, step or None, runner) of the earliest red step of a job feeding a required check; None while there is none."""
    reds = []
    for job in jobs:
        if not feeds_required(job.get("name")):
            continue
        steps = [step for step in job.get("steps") or []
                 if step.get("conclusion") == "failure" and step.get("name") != GROUP and step.get("completed_at")]
        reds += [(step["completed_at"], job["name"], step["name"], job.get("runner_name") or "") for step in steps]
        if not steps and job.get("conclusion") in FAILED:
            reds.append((job.get("completed_at") or "", job["name"], None, job.get("runner_name") or ""))
    return min(reds) if reds else None


def pull_request_verdict(jobs, runner, only=None):
    """The reason to stop: the run's first red required step (of the jobs `only` names, when given), unless it is this runner's own job's."""
    red = first_red([job for job in jobs if only is None or str(job.get("name")).split(":")[0] in only])
    if red is None or (runner and red[3] == runner):
        return None
    step = (red[2] or "the job").replace(", ", "; ")   # announcement() splits causes at ", "
    return f"{red[1]}: {step}: failure"


def judge(environ=os.environ):
    """The verdict this job's `watch` applies, or None when this job does not stop on this event."""
    if environ.get("GITHUB_EVENT_NAME") == "pull_request":
        runner, only = environ.get("RUNNER_NAME", ""), PANEL_STOPS if environ.get("GITHUB_JOB") == "panel" else None
        return lambda jobs: pull_request_verdict(jobs, runner, only)
    return verdict if environ.get("GITHUB_JOB") in LEGACY_JOBS else None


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


def fetch(url, budget=None):
    """The JSON at a GitHub API url, read with $GH_TOKEN; `budget` (a dict) gets the reads left this hour."""
    request = urllib.request.Request(url, headers={"Authorization": f"Bearer {os.environ['GH_TOKEN']}", "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(request, timeout=20) as reply:
        if budget is not None:
            budget["remaining"] = reply.headers.get("X-RateLimit-Remaining")
        return json.load(reply)


def pause(remaining):
    """Seconds to the next poll: longer as the token's hourly reads run low, so the stop never starves the run's other reads."""
    try:
        left = int(remaining)
    except (TypeError, ValueError):
        return POLL_SECONDS
    return POLL_SECONDS if left > 1500 else 60 if left > 500 else 120


def limited_pause(error, now=time.time):
    """Seconds to wait after a rate-limited read (403 or 429 naming the limit), at most two minutes; 0 for any other error."""
    headers = getattr(error, "headers", None) or {}
    if getattr(error, "code", None) not in (403, 429) or not (headers.get("Retry-After") or headers.get("X-RateLimit-Remaining") == "0"):
        return 0
    try:
        wait = float(headers.get("Retry-After") or float(headers.get("X-RateLimit-Reset") or 0) - now())
    except ValueError:   # Retry-After as a date
        wait = 120
    return max(POLL_SECONDS, min(120, wait))


def poll(url=None, budget=None):
    return fetch(url or os.environ["JOBS_URL"], budget)["jobs"]


def watch(environ=os.environ):
    temporary_directory, decide = environ["RUNNER_TEMP"], judge(environ)
    if decide is None:
        return 0
    why, budget = None, {}
    while why is None:
        try:
            why = decide(poll(budget=budget))
        except Exception as error:   # a blip in the API is not a reason to stop or to give up; a rate limit is waited out
            time.sleep(limited_pause(error))
        if why is None:
            time.sleep(pause(budget.get("remaining")))
    with open(f"{temporary_directory}/ci9-stop", "w") as stop_file:
        stop_file.write(f"CI-9: {why}, so this job stopped its remaining work; this commit is red either way. "
                "Fix that job and re-run failed jobs, which re-runs this one too.\n")
    told = set()
    while True:
        table = procs()
        found = victims(table, temporary_directory)
        announce(table, [pid for pid in found if pid not in told], announcement(why))
        told.update(found)
        for pid in found:
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
        time.sleep(1)


if __name__ == "__main__":
    sys.exit(watch())
