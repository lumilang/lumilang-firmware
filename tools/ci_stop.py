#!/usr/bin/env python3
"""ci_stop - stop this job's remaining work once `logic` or `validate` has failed. @req CI-9

    nohup python3 tools/ci_stop.py watch >/dev/null 2>&1 &    from a step; returns at once
    python3 tools/ci_stop.py selftest

The OS job no longer waits for those two jobs. `watch` polls this run attempt's jobs ($JOBS_URL,
$GH_TOKEN) and, when either ends failed, cancelled or timed out, writes the reason to
$RUNNER_TEMP/ci9-stop and from then on kills every `run:` step the runner starts, so each fails at
once, first printing `cancelled because <job> failed first (CI-9 stop)` into that step's log. A step
whose script names `ci-trees` or `ci9-stop` (taking back and parking the build trees, the report) is
left to run. A job that ends first is untouched: its result is its own.
"""
import json
import os
import signal
import subprocess
import sys
import time
import urllib.request

LOGIC, VALIDATE = "probe logic and board data", "lumilang documents"
FAILED = {"failure", "cancelled", "timed_out"}
SPARE = ("ci-trees", "ci9-stop")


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


def poll():
    req = urllib.request.Request(os.environ["JOBS_URL"], headers={
        "Authorization": f"Bearer {os.environ['GH_TOKEN']}", "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.load(r)["jobs"]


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
    return 0 if ok else 1


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "watch":
        sys.exit(watch())
    if cmd == "selftest":
        sys.exit(selftest())
    print(__doc__)
    sys.exit(2)
