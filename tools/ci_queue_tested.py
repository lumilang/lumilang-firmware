#!/usr/bin/env python3
"""ci_queue_tested - a push to main whose commit the merge queue already built and tested whole runs nothing again.  @req CI-70

    python3 tools/ci_queue_tested.py SHA      prints the queue run's id and exits 0 when the queue ran that commit whole, green
    python3 tools/ci_queue_tested.py selftest

The queue's run of `build` is a full run (build.yml's bucket step classifies every event but a pull request, a dispatch with a
base and a push as `--full`), on the commit that the queue then moves main to (a fast-forward: the sha is the same, so the tree is).
The push run that follows would repeat all of it. It is spared only when a `merge_group` run of this workflow, on exactly this sha,
ended `success` (or is still ending: see green_but_for_the_stop_job); the newest such run counts, so a failed re-run is never overruled by an older green one. A direct push, an admin
merge, a commit the queue never built, a red queue run, one with a job still running, an unreadable answer and a missing token all return 1:
the push then runs everything, as before.
"""
import json
import os
import re
import sys
import urllib.request

SHA = re.compile(r"^[0-9a-f]{40}$")
WORKFLOW = "build.yml"
STOP = "the run stops at its first red job"   # build.yml's `stop` job: it ends last, after `CI`


def api(path):
    request = urllib.request.Request(
        f"{os.environ.get('GITHUB_API_URL', 'https://api.github.com')}/repos/{os.environ['GITHUB_REPOSITORY']}/{path}",
        headers={"Authorization": "Bearer " + os.environ["GH_TOKEN"], "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(request, timeout=30) as answer:
        return json.loads(answer.read())


def queue_run(sha, get=api):
    """The id of the newest finished queue run of this sha when it is green, else None."""
    if not SHA.match(sha or ""):
        return None
    runs = get(f"actions/workflows/{WORKFLOW}/runs?head_sha={sha}&event=merge_group&per_page=30")["workflow_runs"]
    runs = [run for run in runs if run.get("head_sha") == sha and run.get("event") == "merge_group"]
    if not runs:
        return None
    newest = max(runs, key=lambda run: (run["created_at"], run["id"]))
    if newest.get("status") == "completed":
        return newest["id"] if newest.get("conclusion") == "success" else None
    return newest["id"] if newest.get("status") == "in_progress" and green_but_for_the_stop_job(newest["id"], get) else None


def green_but_for_the_stop_job(run, get):
    """The queue merges as soon as `CI` is green, and the run itself ends about 80 s later, when its stop job has seen every
    job end: the push starts in between. The queue run then counts when `CI` and every other job ended, none red."""
    jobs = get(f"actions/runs/{run}/jobs?filter=latest&per_page=100")["jobs"]
    if not jobs or len(jobs) >= 100:
        return False
    rest = [job for job in jobs if job.get("name") != STOP]
    ci = [job for job in rest if job.get("name") == "CI"]
    return bool(ci) and ci[0].get("conclusion") == "success" and all(
        job.get("status") == "completed" and job.get("conclusion") in ("success", "skipped") for job in rest)


def selftest():
    sha, other = "a" * 40, "b" * 40

    def runs(*entries):
        base = dict(head_sha=sha, event="merge_group", created_at="2026-12-29T10:00:00Z", id=1, status="completed", conclusion="success")
        return lambda path: {"workflow_runs": [{**base, **entry} for entry in entries]}

    def check(name, got, want):
        if got != want:
            sys.exit(f"selftest: {name}: {got!r}, not {want!r}")
    check("a green queue run spares the push", queue_run(sha, runs({})), 1)
    check("no queue run: everything runs", queue_run(sha, runs()), None)
    check("a red queue run", queue_run(sha, runs({"conclusion": "failure"})), None)
    check("a cancelled queue run", queue_run(sha, runs({"conclusion": "cancelled"})), None)
    going = {"status": "in_progress", "conclusion": None}

    def with_jobs(*jobs):
        def get(path):
            if "/jobs" in path:
                return {"jobs": [{"status": "completed", "conclusion": "success", **job} for job in jobs]}
            return runs(going)(path)
        return get
    ci, stop = {"name": "CI"}, {"name": STOP, "status": "in_progress", "conclusion": None}
    check("going, CI green and only the stop job left: the push is spared", queue_run(sha, with_jobs(ci, stop, {"name": "x"})), 1)
    check("going, a job still running", queue_run(sha, with_jobs(ci, stop, {"name": "x", "status": "in_progress", "conclusion": None})), None)
    check("going, a job red", queue_run(sha, with_jobs(ci, stop, {"name": "x", "conclusion": "failure"})), None)
    check("going, CI not green", queue_run(sha, with_jobs({"name": "CI", "conclusion": "failure"}, stop)), None)
    check("going, no CI job", queue_run(sha, with_jobs(stop, {"name": "x"})), None)
    check("going, no jobs", queue_run(sha, with_jobs()), None)
    check("going, a skipped job is no red", queue_run(sha, with_jobs(ci, stop, {"name": "x", "conclusion": "skipped"})), 1)
    check("another sha is no evidence", queue_run(sha, runs({"head_sha": other})), None)
    check("another event is no evidence", queue_run(sha, runs({"event": "pull_request"})), None)
    check("the newest run counts, a red one after a green one", queue_run(sha, runs(
        {}, {"id": 2, "created_at": "2026-12-29T11:00:00Z", "conclusion": "failure"})), None)
    check("the newest run counts, a green one after a red one", queue_run(sha, runs(
        {"conclusion": "failure"}, {"id": 2, "created_at": "2026-12-29T11:00:00Z"})), 2)
    check("a short sha asks nobody", queue_run("abc", lambda path: sys.exit("asked")), None)
    check("an empty sha asks nobody", queue_run("", lambda path: sys.exit("asked")), None)
    saved = {key: os.environ.pop(key, None) for key in ("GH_TOKEN", "GITHUB_REPOSITORY")}
    check("no token: everything runs", main(["a" * 40]), 1)
    check("no sha: everything runs", main([]), 1)
    for key, value in saved.items():
        if value is not None:
            os.environ[key] = value
    # The claim in the docstring, held to the workflow: a merge_group event reaches the bucket step's `*)` arm, a full run.
    text = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".github", "workflows", "build.yml")).read()
    arms = re.findall(r"^ {12}(\w+)\) ", text.split("case \"$GITHUB_EVENT_NAME\" in", 1)[1].split("esac", 1)[0], re.M)
    check("the stop job is named as build.yml names it", f"name: {STOP}" in text, True)
    check("the bucket step names no merge_group arm", sorted(arms), ["pull_request", "push", "workflow_dispatch"])
    print("ci_queue_tested selftest: ok")


def main(argv):
    if argv == ["selftest"]:
        return selftest()
    if len(argv) != 1 or not os.environ.get("GH_TOKEN") or not os.environ.get("GITHUB_REPOSITORY"):
        return 1
    try:
        run = queue_run(argv[0])
    except Exception as why:   # an unreadable answer runs everything
        print(f"::warning::the queue run of {argv[0][:8]} could not be read ({why}): this push runs everything", file=sys.stderr)
        return 1
    if run is None:
        return 1
    print(run)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
