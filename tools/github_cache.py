#!/usr/bin/env python3
"""github_cache - GitHub REST reads through one on-disk cache that every tool on this pod shares.

The account's REST budget is 5,000 calls an hour, shared by every token of the
user: the orchestrator, every agent, every lab's GH_PAT. On 2026-11-26 it ran
out at about 10:47Z because waits re-read whole PRs every minute (31 REST calls
for one `prgate.py` run). A read here sends the ETag of the answer it last got;
an unchanged answer comes back as `304 Not Modified`, which GitHub does not
count against the budget. Every answer's rate headers are kept, so any tool can
see how much of the shared budget is left and back off below 20 %.

    github_cache.py budget     the shared budget as last seen, and whether tools back off
    github_cache.py selftest   the 304 path, pages, kept answers and the budget, with a fake gh

The cache lives under `$XDG_CACHE_HOME/display-fleet-github` (else
`~/.cache/...`): one directory per pod, not per node, because pods share no
home. It holds API answers, never a token.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

LOW_SHARE = 0.20   # below this share of the hourly limit, tools say so and waits back off
RATE_STALE_SECONDS = 600   # an older budget reading is asked again from /rate_limit, which costs nothing
UNSET_TIME = "0001-01-01T00:00:00Z"   # what `gh run view --json jobs` prints for a time not yet set


class GithubError(Exception):
    """GitHub could not be asked, or answered with an error; the message carries `HTTP <status>`."""


def cache_directory():
    base = os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache")
    path = Path(base) / "display-fleet-github"
    path.mkdir(parents=True, exist_ok=True, mode=0o700)
    return path


def run_gh(arguments, timeout=None):
    """(exit status, stdout, stderr) of one `gh` call, killed by hand at `timeout`.

    A portable lab's sandbox can refuse the kill with an OSError, which
    `subprocess.run()` would let escape past the timeout (#3192)."""
    if not shutil.which("gh"):
        raise GithubError("gh is not on PATH - this tree talks to GitHub through gh (CLAUDE.md)")
    process = subprocess.Popen(["gh", *arguments], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                               errors="replace")   # a diff may hold bytes no text decodes
    try:
        stdout, stderr = process.communicate(timeout=timeout)
    except subprocess.TimeoutExpired as error:
        try:
            process.kill()
        except OSError:
            pass   # a refused kill (#3192): the timeout stays the failure reported
        else:
            process.communicate()
        raise GithubError(f"gh {' '.join(arguments[:3])} did not answer within {timeout:.0f}s") from error
    return process.returncode, stdout, stderr


def _entry_path(key):
    return cache_directory() / (hashlib.sha256(key.encode()).hexdigest() + ".json")


def _load(key):
    try:
        return json.loads(_entry_path(key).read_text())
    except (OSError, ValueError):
        return None


def _store(path, value):
    """Written whole and renamed, so a reader in another process never sees half an entry."""
    handle, temporary = tempfile.mkstemp(dir=path.parent, prefix=".partial-")
    with os.fdopen(handle, "w") as stream:
        json.dump(value, stream)
    os.replace(temporary, path)


def split_answer(text):
    """(status, {header: value} lower-cased, body) of `gh api -i` output; status 0 when there is none."""
    blank = re.search(r"\r?\n\r?\n", text)
    head, body = (text[:blank.start()], text[blank.end():]) if blank else (text, "")
    lines = head.splitlines()
    found = re.match(r"HTTP/[\d.]+ (\d{3})", lines[0]) if lines else None
    if not found:
        return 0, {}, text
    headers = {}
    for line in lines[1:]:
        name, _, value = line.partition(":")
        headers[name.strip().lower()] = value.strip()
    return int(found.group(1)), headers, body


def remember_rate(headers):
    """Keep the budget an answer reports, per resource (`core`, `graphql`), for every tool here."""
    resource = headers.get("x-ratelimit-resource")
    if not resource or "x-ratelimit-remaining" not in headers:
        return
    rates = _load("rate") or {}
    rates[resource] = {"limit": int(headers.get("x-ratelimit-limit", 0)),
                       "remaining": int(headers["x-ratelimit-remaining"]),
                       "reset": int(headers.get("x-ratelimit-reset", 0)), "seen": time.time()}
    _store(_entry_path("rate"), rates)


def read(path, accept=None, kept=False, timeout=None):
    """The body of `GET path`, revalidated by ETag: a 304 is answered from the cache at no cost.

    `kept`: the answer can never change (an address pinned to a commit sha, a
    finished job's log), so a cached one is returned without asking at all.
    A 404 is cached too when `kept`, because a 404 at a sha stays a 404."""
    key = f"GET {path} {accept or ''}"
    entry = _load(key)
    if kept and entry is not None:
        return _answered(entry, path)
    arguments = ["api", "-i", "--method", "GET", path]
    if accept:
        arguments += ["-H", f"Accept: {accept}"]
    if entry and entry.get("etag"):
        arguments += ["-H", f"If-None-Match: {entry['etag']}"]
    _, stdout, stderr = run_gh(arguments, timeout=timeout)
    status, headers, body = split_answer(stdout)
    remember_rate(headers)
    if status == 304 and entry is not None:
        return _answered(entry, path)
    if status == 0:
        raise GithubError(f"gh api {path} failed: {(stderr.strip().splitlines() or ['no message'])[-1]}")
    entry = {"status": status, "etag": headers.get("etag"), "link": headers.get("link", ""), "body": body}
    if status < 400 or (kept and status == 404):
        _store(_entry_path(key), entry)
    return _answered(entry, path)


def _answered(entry, path):
    if entry["status"] >= 400:
        raise GithubError(f"gh api {path} failed: HTTP {entry['status']}: {entry['body'][:300]}")
    return entry["body"]


def read_json(path, kept=False, timeout=None):
    body = read(path, kept=kept, timeout=timeout)
    return json.loads(body) if body.strip() else None


def next_page(path):
    """The `rel="next"` address of the cached answer for `path`, relative to the API root, or None."""
    entry = _load(f"GET {path} ") or {}
    found = re.search(r'<https://api\.github\.com/([^>]+)>;\s*rel="next"', entry.get("link", ""))
    return found.group(1) if found else None


def read_pages(path, field=None, timeout=None):
    """Every page of a listing, each page revalidated on its own. `field`: the
    list inside a wrapping object (`jobs`, `workflow_runs`), else the answer is the list."""
    items, page = [], path
    while page:
        answer = read_json(page, timeout=timeout)
        batch = (answer or {}).get(field) if field else answer
        if not isinstance(batch, list):
            raise GithubError(f"{page} came back as {type(batch).__name__}, not a list")
        items += batch
        page = next_page(page)
    return items


def kept_text(key, produce):
    """`produce()` once for an answer that never changes (a finished job's log), then from the cache; None is not kept."""
    entry = _load(f"KEPT {key}")
    if entry is not None:
        return entry["text"]
    text = produce()
    if text is not None:
        _store(_entry_path(f"KEPT {key}"), {"text": text})
    return text


def budget(resource="core", timeout=30):
    """{limit, remaining, reset, seen} as last seen by any tool here, asked of
    `/rate_limit` (free) when no reading is fresh; None when it cannot be read."""
    rates = _load("rate") or {}
    reading = rates.get(resource)
    if reading and time.time() - reading.get("seen", 0) < RATE_STALE_SECONDS:
        return reading
    try:
        code, stdout, _ = run_gh(["api", "rate_limit"], timeout=timeout)
        resources = json.loads(stdout)["resources"] if code == 0 else {}
    except (GithubError, ValueError, KeyError):
        return reading
    now = time.time()
    for name, values in resources.items():
        rates[name] = {"limit": values.get("limit", 0), "remaining": values.get("remaining", 0),
                       "reset": values.get("reset", 0), "seen": now}
    _store(_entry_path("rate"), rates)
    return rates.get(resource)


def budget_low(reading):
    """Seconds until the budget refills when under `LOW_SHARE` of its limit, else 0."""
    if not reading or not reading.get("limit"):
        return 0
    if reading["remaining"] >= LOW_SHARE * reading["limit"]:
        return 0
    return max(0, reading["reset"] - time.time())


def budget_line(reading):
    """One line saying the shared budget is low, or None when it is not."""
    wait = budget_low(reading)
    if not wait:
        return None
    refill = time.strftime("%H:%MZ", time.gmtime(reading["reset"]))
    return (f"GitHub budget low: {reading['remaining']} of {reading['limit']} REST calls left until {refill}, "
            f"shared by every tool and agent; waits back off until then")


# --- the gh CLI shapes prgate reads, from REST answers ----------------------------------------------

def run_in_gh_shape(run):
    """A REST workflow run as `gh run list --json` names its fields."""
    return {"workflowName": run.get("name"), "status": run.get("status"), "conclusion": run.get("conclusion") or "",
            "databaseId": run.get("id"), "url": run.get("html_url"), "headSha": run.get("head_sha"),
            "event": run.get("event"), "createdAt": run.get("created_at"), "headBranch": run.get("head_branch")}


def _step_in_gh_shape(step):
    return {"completedAt": step.get("completed_at") or UNSET_TIME, "conclusion": step.get("conclusion") or "",
            "name": step.get("name"), "number": step.get("number"),
            "startedAt": step.get("started_at") or UNSET_TIME, "status": step.get("status")}


def job_in_gh_shape(job):
    """A REST job as `gh run view --json jobs` names its fields."""
    return {"completedAt": job.get("completed_at") or UNSET_TIME, "conclusion": job.get("conclusion") or "",
            "databaseId": job.get("id"), "name": job.get("name"),
            "startedAt": job.get("started_at") or UNSET_TIME, "status": job.get("status"),
            "steps": [_step_in_gh_shape(step) for step in job.get("steps") or []], "url": job.get("html_url")}


# --- selftest -----------------------------------------------------------------------------------------

def _answer(status, body, etag=None, link=None, remaining=4000):
    head = [f"HTTP/2.0 {status} X", "X-Ratelimit-Limit: 5000", f"X-Ratelimit-Remaining: {remaining}",
            "X-Ratelimit-Reset: 4102444800", "X-Ratelimit-Resource: core"]
    head += [f"Etag: {etag}"] if etag else []
    head += [f"Link: {link}"] if link else []
    return "\r\n".join(head) + "\r\n\r\n" + body


# PR #4639's first job of build run 45801507185 on 2026-11-26, one step kept: `gh run view --json jobs`, then REST.
RECORDED_GH_JOB = {
    "completedAt": "2026-11-26T10:28:10Z", "conclusion": "success", "databaseId": 139845615536, "name": "what changed",
    "startedAt": "2026-11-26T10:27:52Z", "status": "completed",
    "steps": [{"completedAt": "2026-11-26T10:27:56Z", "conclusion": "success", "name": "Set up job", "number": 1,
               "startedAt": "2026-11-26T10:27:54Z", "status": "completed"}],
    "url": "https://github.com/OWNER/lumilang/actions/runs/45801507185/job/139845615536"}
RECORDED_REST_JOB = {
    "id": 139845615536, "name": "what changed", "status": "completed", "conclusion": "success",
    "started_at": "2026-11-26T10:27:52Z", "completed_at": "2026-11-26T10:28:10Z",
    "html_url": "https://github.com/OWNER/lumilang/actions/runs/45801507185/job/139845615536",
    "steps": [{"name": "Set up job", "status": "completed", "conclusion": "success", "number": 1,
               "started_at": "2026-11-26T10:27:54Z", "completed_at": "2026-11-26T10:27:56Z"}]}

# The `commit rule` run of the same head: `gh run list --json`, then REST.
RECORDED_GH_RUN = {
    "conclusion": "failure", "createdAt": "2026-11-26T10:27:29Z", "databaseId": 45801507105, "event": "pull_request",
    "headBranch": "board-flag-repair", "headSha": "e852a965df4e976d54f2033424826cac7398a21f", "status": "completed",
    "url": "https://github.com/OWNER/lumilang/actions/runs/45801507105", "workflowName": "commit rule"}
RECORDED_REST_RUN = {
    "id": 45801507105, "name": "commit rule", "display_title": "The install test mends a mirror or wrong colours.",
    "status": "completed", "conclusion": "failure",
    "html_url": "https://github.com/OWNER/lumilang/actions/runs/45801507105",
    "head_sha": "e852a965df4e976d54f2033424826cac7398a21f", "event": "pull_request",
    "created_at": "2026-11-26T10:27:29Z", "head_branch": "board-flag-repair"}


class _FakeGithub:
    """Stands in for `gh`: answers by path, honours If-None-Match, and counts the calls that would cost."""

    def __init__(self, pages):
        self.pages, self.asked, self.charged = pages, [], 0

    def __call__(self, arguments, timeout=None):
        path = arguments[4]
        self.asked.append(path)
        status, body, etag, link = self.pages[path]
        sent = next((value for value in arguments if value.startswith("If-None-Match: ")), None)
        if etag and sent == f"If-None-Match: {etag}":
            return 1, _answer(304, "", etag), "gh: HTTP 304"
        self.charged += 1
        return (0 if status < 400 else 1), _answer(status, body, etag, link), ""


class _NeverAnswers:
    """Stands in for the `gh` child: it never answers, and its kill fails like a sandbox's that refuses to signal it."""
    args, returncode = ["gh"], None

    def __init__(self, kill_error):
        self.kill_error, self.killed = kill_error, False

    def communicate(self, timeout=None):
        if timeout is None:
            self.returncode = -9   # the reap after a kill that landed
            return "", ""
        raise subprocess.TimeoutExpired(self.args, timeout)

    def kill(self):
        self.killed = True
        if self.kill_error is not None:
            raise self.kill_error


def kill_checks(check):
    """#3192: a refused kill (PermissionError or a bare OSError) never crashes the tool; the timeout is reported."""
    from unittest import mock
    for kill_error in (PermissionError("Operation not permitted"), OSError("not permitted"), None):
        child = _NeverAnswers(kill_error)
        with mock.patch.object(subprocess, "Popen", lambda *arguments, child=child, **options: child), \
                mock.patch.object(shutil, "which", lambda name: name):   # a CI runner has no gh to find
            try:
                run_gh(["pr", "view", "1"], timeout=1)
                raised = None
            except GithubError as error:
                raised = error
        check(f"a kill {'refused with ' + type(kill_error).__name__ if kill_error else 'that lands'} "
              f"reports the timeout", child.killed and raised is not None and "did not answer within 1s" in str(raised))


def selftest_checks(check):
    global run_gh
    kill_checks(check)
    original = run_gh
    with tempfile.TemporaryDirectory() as home:
        os.environ["XDG_CACHE_HOME"] = home
        fake = _FakeGithub({
            "repos/o/r/rules": (200, "[1]", 'W/"a"', None),
            "repos/o/r/list?page=1": (200, "[1, 2]", '"p1"', '<https://api.github.com/repos/o/r/list?page=2>; rel="next"'),
            "repos/o/r/list?page=2": (200, "[3]", '"p2"', None),
            "repos/o/r/contents?ref=sha": (404, '{"message": "Not Found"}', None, None),
        })
        run_gh = fake
        try:
            first, second = read_json("repos/o/r/rules"), read_json("repos/o/r/rules")
            check("an unchanged answer is revalidated and costs one call, not two",
                  first == second == [1] and fake.charged == 1 and len(fake.asked) == 2)
            check("pages follow the Link header and each page is revalidated on its own",
                  read_pages("repos/o/r/list?page=1") == [1, 2, 3] == read_pages("repos/o/r/list?page=1")
                  and fake.charged == 3)
            for _ in range(2):
                try:
                    read("repos/o/r/contents?ref=sha", kept=True)
                    check("a 404 is raised", False)
                except GithubError as error:
                    check("a 404 is raised with its status", "HTTP 404" in str(error))
            check("a kept 404 is asked once", fake.asked.count("repos/o/r/contents?ref=sha") == 1)
            produced = []
            for _ in range(2):
                kept_text("log 1", lambda: produced.append(1) or "text")
            check("a kept text is produced once", produced == [1])
            check("the budget is read from the answers' headers", budget()["remaining"] == 4000)
            low = {"limit": 5000, "remaining": 999, "reset": time.time() + 60, "seen": time.time()}
            check("under 20 % of the limit is low, and the line says until when",
                  budget_low(low) > 0 and "999 of 5000" in budget_line(low))
            check("at 20 % it is not", budget_line(dict(low, remaining=1000)) is None)
            check("a recorded REST job reads exactly as gh printed the same job",
                  job_in_gh_shape(RECORDED_REST_JOB) == RECORDED_GH_JOB)
            check("a recorded REST run reads exactly as gh printed the same run",
                  run_in_gh_shape(RECORDED_REST_RUN) == RECORDED_GH_RUN)
            check("a gh job's unset time and conclusion read as gh prints them",
                  job_in_gh_shape({"id": 1, "status": "in_progress", "steps": [{"name": "s"}]})
                  == {"completedAt": UNSET_TIME, "conclusion": "", "databaseId": 1, "name": None,
                      "startedAt": UNSET_TIME, "status": "in_progress", "url": None,
                      "steps": [{"completedAt": UNSET_TIME, "conclusion": "", "name": "s", "number": None,
                                 "startedAt": UNSET_TIME, "status": None}]})
        finally:
            run_gh = original
            del os.environ["XDG_CACHE_HOME"]


def run_selftest():
    failed = []

    def check(what, condition):
        print(f"  {'ok  ' if condition else 'FAIL'} {what}")
        if not condition:
            failed.append(what)
    selftest_checks(check)
    print(f"github_cache selftest: {'FAILED ' + str(len(failed)) if failed else 'all passed'}")
    return 1 if failed else 0


def show_budget():
    for resource in ("core", "graphql"):
        reading = budget(resource)
        if not reading:
            print(f"{resource}: could not be read")
            continue
        print(f"{resource}: {reading['remaining']} of {reading['limit']} left, refills "
              f"{time.strftime('%H:%MZ', time.gmtime(reading['reset']))}"
              + (" - LOW, tools back off" if budget_low(reading) else ""))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("budget", "selftest"))
    arguments = parser.parse_args()
    return show_budget() if arguments.command == "budget" else run_selftest()


if __name__ == "__main__":
    sys.exit(main())
