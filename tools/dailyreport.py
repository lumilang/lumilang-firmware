#!/usr/bin/env python3
"""dailyreport.py - say that a CI run nobody watches is red, late or unrecorded. @req CI-9 @req CI-57

    python3 tools/dailyreport.py [--dry-run]                          build.yml's red run, and the merges to bisect
    python3 tools/dailyreport.py workflow [--log FILE] [--dry-run]    another workflow's run whose work did not succeed
    python3 tools/dailyreport.py watch [--dry-run]                    is every scheduled workflow running and recorded?

All read GITHUB_REPOSITORY, GITHUB_REPOSITORY_OWNER and GH_TOKEN; each opens its issue, assigned to the repository
owner so somebody is notified, or comments on the open one (an open issue that lost its owner gets the owner back).
GitHub assigns nobody to an organisation and refuses the whole issue (422), so one an organisation owns is unassigned.
The token only authorizes; --dry-run reads, prints and writes nothing.

`build` and `workflow` also read GITHUB_EVENT_NAME, GITHUB_RUN_ID, GITHUB_SHA and NEEDS_JSON (the `needs` context).
`build` runs as the last job of a build.yml run on main (scheduled, or a push: the post-merge tier) with a failed job,
a cancelled one too on the schedule, where a time limit ends a job so. Both events report to `Main is red after a
merge` (label ci-post-merge) with the first-parent merges since the last green run of the event; it reverts nothing.
`workflow` reads GITHUB_WORKFLOW, reports to that workflow's issue (label ci-red-NAME) and quotes the end of --log,
which outlives the run's logs.
`watch` runs outside GitHub Actions (a scheduled job of the runners, which mounts this one file: standard library
only). One read per scheduled workflow; the issue (label ci-late-NAME) says that the newest scheduled run is over
36 h old, or that run numbers have a gap (not for build.yml, whose runs pushes and pull requests number too).
Exit 1 when a workflow could not be read or reported.
"""
import argparse
import datetime
import json
import os
import re
import subprocess
import sys
import urllib.request
from pathlib import Path

# event -> (issue title, label)
POST_MERGE = ("Main is red after a merge", "ci-post-merge")
REPORTS = {"schedule": POST_MERGE, "push": POST_MERGE}
KINDS = {"schedule": "the nightly (scheduled) run", "push": "a push to main"}
# Every workflow with a `schedule:`; True where pushes and pull requests number its runs too (test_dailyreport.py).
SCHEDULED = {"build.yml": True, "ci-budget.yml": False, "lumilang-fuzz.yml": False, "fuzz.yml": False,
             "dependency-freshness.yml": False}
STALE_HOURS = 36
RECORDS = 50   # one page: the newest two scheduled runs and any dispatched between them
LOG_TAIL = 60000   # an issue body holds 65,536 characters


def api(path, data=None):
    request = urllib.request.Request(
        "https://api.github.com" + path, data=json.dumps(data).encode() if data else None,
        headers={"Authorization": "token " + os.environ["GH_TOKEN"], "Accept": "application/vnd.github+json",
                 "User-Agent": "dailyreport"})
    with urllib.request.urlopen(request, timeout=60) as response:
        return json.loads(response.read() or b"null")


def assignees(owner, get=api):
    """[owner] where the repository's owner is a person, [] where it is an organisation, which GitHub assigns nothing."""
    return [owner] if get("/users/%s" % owner)["type"] == "User" else []


def file_issue(title, label, text, dry_run):
    """Comment on the open issue labelled `label`, else open `title`; assigned to the repository owner, a person."""
    if dry_run:
        print("%s [%s]\n%s" % (title, label, text))
        return
    repository, assigned = os.environ["GITHUB_REPOSITORY"], assignees(os.environ["GITHUB_REPOSITORY_OWNER"], api)
    open_issues = api("/repos/%s/issues?state=open&labels=%s" % (repository, label))
    if open_issues:
        number = open_issues[0]["number"]
        if not set(assigned) <= {who["login"] for who in open_issues[0].get("assignees") or []}:
            api("/repos/%s/issues/%s/assignees" % (repository, number), {"assignees": assigned})
        api("/repos/%s/issues/%s/comments" % (repository, number), {"body": text})
    else:
        api("/repos/%s/issues" % repository, {"title": title, "body": text, "labels": [label], "assignees": assigned})


def label_for(prefix, name):
    return prefix + re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")


def run_url():
    return "https://github.com/%s/actions/runs/%s" % (os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_RUN_ID"])


def last_green(repository, run_id, event):
    runs = api("/repos/%s/actions/workflows/build.yml/runs?event=%s&branch=main&status=success&per_page=5" % (repository, event))
    return next((run["head_sha"] for run in runs["workflow_runs"] if str(run["id"]) != run_id), "")


def merges(since, head):
    since_args = ["%s..%s" % (since, head)] if since else ["--since=2 days ago", head]
    log = subprocess.run(["git", "log", "--first-parent", "--format=- %h %s (%an)", "--max-count=60", *since_args],
                         capture_output=True, text=True)
    return log.stdout.strip() or "(none found)" if log.returncode == 0 else "(git log failed: %s)" % log.stderr.strip()


def body(failed, since, head, event):
    return "\n".join([
        "Reported by %s" % KINDS[event],
        "Failed: %s" % ", ".join(failed),
        "Run: %s" % run_url(),
        "Last green %s run: %s" % (event, since[:10] if since else "none found"),
        "Merges since it, newest first - bisect these with `workflow_dispatch` on a suspect commit:",
        merges(since, head)])


def build_report(dry_run):
    event = os.environ["GITHUB_EVENT_NAME"]
    if event not in REPORTS:
        print("dailyreport: a %s run has no issue of its own (%s)" % (event, ", ".join(REPORTS)), file=sys.stderr)
        return 2
    title, label = REPORTS[event]
    repository, run_id, head = (os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_RUN_ID"], os.environ["GITHUB_SHA"])
    needs = json.loads(os.environ["NEEDS_JSON"])
    # A push that waits is cancelled by the next one; a scheduled job is cancelled by its time limit.
    red = ("failure", "cancelled") if event == "schedule" else ("failure",)
    failed = sorted(job for job, outcome in needs.items() if outcome.get("result") in red)
    file_issue(title, label, body(failed, last_green(repository, run_id, event), head, event), dry_run)
    return 0


def workflow_report(log, dry_run):
    name = os.environ["GITHUB_WORKFLOW"]
    needs = json.loads(os.environ["NEEDS_JSON"])
    outcomes = ", ".join("%s: %s" % (job, outcome.get("result")) for job, outcome in sorted(needs.items()))
    lines = ["The %s run of %s did not succeed (%s)." % (os.environ["GITHUB_EVENT_NAME"], name, outcomes),
             "Run: %s at %s" % (run_url(), os.environ["GITHUB_SHA"][:10])]
    if log and Path(log).is_file():   # a job that died early left none
        lines += ["", "~~~~", Path(log).read_text(errors="replace")[-LOG_TAIL:], "~~~~"]
    file_issue("The %s workflow did not succeed" % name, label_for("ci-red-", name), "\n".join(lines), dry_run)
    return 0


def record_problems(runs, numbered_by_changes, now):
    """What is wrong with one workflow's runs, listed newest first; empty when nothing is."""
    scheduled = [run for run in runs if run["event"] == "schedule"]
    if not scheduled:
        return ["No scheduled run is listed."]
    problems = []
    newest = scheduled[0]
    created = datetime.datetime.fromisoformat(newest["created_at"].replace("Z", "+00:00"))
    age_hours = (now - created).total_seconds() / 3600
    if age_hours > STALE_HOURS:
        problems.append("The newest scheduled run, #%d of %s, is %d hours old; the limit is %d." %
                        (newest["run_number"], newest["created_at"], age_hours, STALE_HOURS))
    if not numbered_by_changes:
        floor = scheduled[1]["run_number"] if len(scheduled) > 1 else 0
        numbers = [run["run_number"] for run in runs if run["run_number"] >= floor]
        problems += ["No run is listed between #%d and #%d." % (older, newer)
                     for newer, older in zip(numbers, numbers[1:]) if newer - older > 1]
    return problems


def watch(dry_run):
    repository = os.environ["GITHUB_REPOSITORY"]
    now = datetime.datetime.now(datetime.timezone.utc)
    unread = 0
    for workflow, numbered_by_changes in SCHEDULED.items():
        query = "event=schedule&per_page=2" if numbered_by_changes else "per_page=%d" % RECORDS
        try:   # one workflow that cannot be read or reported does not hide the others
            runs = api("/repos/%s/actions/workflows/%s/runs?%s" % (repository, workflow, query))["workflow_runs"]
            problems = record_problems(runs, numbered_by_changes, now)
            print("%s: %s" % (workflow, " ".join(problems) or "ok"), flush=True)
            if problems:
                text = "\n".join(problems + ["Runs: https://github.com/%s/actions/workflows/%s" % (repository, workflow)])
                file_issue("Scheduled runs of %s are late or unrecorded" % workflow, label_for("ci-late-", workflow),
                           text, dry_run)
        except OSError as error:   # urllib's errors, HTTP refusals among them
            print("dailyreport: %s was not checked or reported: %s" % (workflow, error), file=sys.stderr)
            unread += 1
    return 1 if unread else 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("mode", nargs="?", default="build", choices=("build", "workflow", "watch"))
    parser.add_argument("--log", help="workflow: a file whose end the issue quotes")
    parser.add_argument("--dry-run", action="store_true")
    arguments = parser.parse_args(argv)
    if arguments.mode == "watch":
        return watch(arguments.dry_run)
    if arguments.mode == "workflow":
        return workflow_report(arguments.log, arguments.dry_run)
    return build_report(arguments.dry_run)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
