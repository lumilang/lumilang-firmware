#!/usr/bin/env python3
"""ci_queue_tested - a push to main whose commit the merge queue already built and tested whole runs nothing again.  @req CI-70

    python3 tools/ci_queue_tested.py SHA      prints the queue run's id and exits 0 when the queue ran that commit whole, green
    python3 tools/ci_queue_tested.py selftest

The queue's run of `build` is a full run (build.yml's bucket step classifies every event but a pull request, a dispatch with a
base and a push as `--full`), on the commit that the queue then moves main to (a fast-forward: the sha is the same, so the tree is).
The push run that follows would repeat all of it. It is spared only when a `merge_group` run of this workflow, on exactly this sha,
ended `success`; the newest such run counts, so a failed re-run is never overruled by an older green one. A direct push, an admin
merge, a commit the queue never built, a red or still running queue run, an unreadable answer and a missing token all return 1:
the push then runs everything, as before.
"""
import json
import os
import re
import sys
import urllib.request

SHA = re.compile(r"^[0-9a-f]{40}$")
WORKFLOW = "build.yml"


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
    return newest["id"] if newest.get("status") == "completed" and newest.get("conclusion") == "success" else None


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
    check("a queue run still going", queue_run(sha, runs({"status": "in_progress", "conclusion": None})), None)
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
