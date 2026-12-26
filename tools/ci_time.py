#!/usr/bin/env python3
"""ci_time - name the pull request that adds CI time, and report the week's CI time. @req CI-23

    python3 tools/ci_time.py status RUN_ID [--blocking] [--dry-run]
    python3 tools/ci_time.py week [--dry-run]
    python3 tools/ci_time.py selftest

`status` reads a finished pull-request run of build.yml and every push run of build.yml on main in the
last 7 days, and names each step of the run at least 20 s and 50 % over that step's median on main, and
each step over 10 s that main never ran. It writes the check `CI time` on the run's head commit: `neutral`
in shadow mode, whatever it finds; with --blocking, `failure` on a finding unless the repository owner
labelled the pull request `ci-time-ok`.
`week` reads the pull-request runs of the last 7 days and of the 7 before: run wall (start to the last
required check) median_wall and slow_wall, each required job's, and the five steps that rose most, each with the pull
request whose run first showed the rise. It comments on the open issue `CI time, week NN` or opens it,
and assigns the owner when wall slow_wall is over 240 s or rose more than 10 %.
GitHub unreadable exits 2: no measurement is no result. Reads GH_TOKEN and GITHUB_REPOSITORY.
"""
import argparse
import datetime
import statistics
import sys
from concurrent.futures import ThreadPoolExecutor

from cibudget import BOOKKEEPING, real_work, secs
from dailyreport import api as write_api, assignees
from github_api import CannotAsk, api, slug

CHECK = "CI time"
OVERRIDE = "ci-time-ok"
LABEL = "ci-time"
REQUIRED = ("probe (esp32)", "probe (esp32s3)", "panel app (esp32s3)", "probe logic and board data",
            "lumilang documents", "the OS, booted on a host", "lvglcmp ratchet (CAP-3)")
SLOWER_SECONDS, SLOWER_RATIO, NEW_SECONDS = 20, 1.5, 10
WALL_LIMIT_SECONDS, WEEK_RISE = 240, 1.1
DAYS = 7


def now():
    return datetime.datetime.now(datetime.timezone.utc)


def when(stamp):
    return datetime.datetime.fromisoformat(stamp.replace("Z", "+00:00"))


def runs(event, since, until, limit, get=api):
    """Finished build.yml runs of `event` created in [since, until), newest first, at most `limit`."""
    query = (f"/repos/{slug()}/actions/workflows/build.yml/runs?event={event}&status=completed&per_page=100"
             f"&created={since:%Y-%m-%d}..{until:%Y-%m-%d}" + ("&branch=main" if event == "push" else ""))
    found = []
    for page in range(1, (limit + 99) // 100 + 1):
        batch = get(f"{query}&page={page}")["workflow_runs"]
        found += [run for run in batch if run["conclusion"] in ("success", "failure") and since <= when(run["created_at"]) < until]
        if len(batch) < 100:
            break
    return found[:limit]


def jobs_of(run_list, get=api):
    with ThreadPoolExecutor(5) as pool:
        return list(pool.map(lambda run: get(f"/repos/{slug()}/actions/runs/{run['id']}/jobs?per_page=100")["jobs"], run_list))


def step_times(jobs):
    """{(job, step): seconds} of the steps that ran, in jobs that did real work; the parts of a sharded context are one job, a step is the slowest part's."""
    out = {}
    for job in jobs:
        if job.get("conclusion") not in ("success", "failure") or not real_work(job):
            continue
        for step in job.get("steps", []):
            if step.get("conclusion") in ("success", "failure") and step.get("completed_at") and step["name"] not in BOOKKEEPING:
                key = (required_of(job["name"]) or job["name"], step["name"])
                out[key] = max(out.get(key, 0), secs(step))
    return out


def medians(samples):
    """{key: median} over a list of step_times() maps."""
    pooled = {}
    for one in samples:
        for key, value in one.items():
            pooled.setdefault(key, []).append(value)
    return {key: statistics.median(values) for key, values in pooled.items()}


def findings(this_run, baseline):
    """Lines naming each step that slowed past both thresholds, or is new and over NEW_SECONDS."""
    out = []
    for (job, step), took in sorted(this_run.items()):
        median = baseline.get((job, step))
        if median is None and took > NEW_SECONDS:
            out.append(f"{job} / {step}: {took} s, a step main has not run in {DAYS} days")
        elif median is not None and took - median >= SLOWER_SECONDS and took >= median * SLOWER_RATIO:
            out.append(f"{job} / {step}: {took} s against main's median {median:.0f} s (+{took - median:.0f} s)")
    return out


def owner_override(pull, get=api):
    """True when the last `ci-time-ok` label on the pull request was applied by the repository owner."""
    owner = slug().split("/")[0]
    events = get(f"/repos/{slug()}/issues/{pull}/events?per_page=100")
    labelled = [event for event in events if event.get("event") == "labeled" and event.get("label", {}).get("name") == OVERRIDE]
    return bool(labelled) and labelled[-1]["actor"]["login"] == owner


def verdict(found, blocking, overridden):
    if not blocking:
        return "neutral"
    return "failure" if found and not overridden else "success"


def report_status(run_id, blocking, dry_run):
    run = api(f"/repos/{slug()}/actions/runs/{run_id}")
    this_run = step_times(jobs_of([run])[0])
    main = medians(step_times(jobs) for jobs in jobs_of(runs("push", now() - datetime.timedelta(days=DAYS), now(), 40)))
    found = findings(this_run, main)
    pulls = [pull["number"] for pull in run.get("pull_requests") or []]
    overridden = bool(found and blocking and pulls and owner_override(pulls[0]))
    conclusion = verdict(found, blocking, overridden)
    title = (f"{len(found)} step(s) slower than main" if found else "no step slower than main") + \
        ("" if blocking else " (shadow: never blocks)")
    summary = "\n".join(["Each step against its median over main's push runs of the last 7 days "
                         f"(flag: +{SLOWER_SECONDS} s and +{SLOWER_RATIO - 1:.0%}, or a new step over {NEW_SECONDS} s).", "",
                         *(f"- {line}" for line in found)] + ([f"Overridden by the owner's `{OVERRIDE}` label."] if overridden else []))
    print(f"{CHECK}: {conclusion} - {title}\n{summary}")
    if not dry_run:
        write_api(f"/repos/{slug()}/check-runs", {"name": CHECK, "head_sha": run["head_sha"], "status": "completed",
                                                  "conclusion": conclusion, "output": {"title": title, "summary": summary}})
    return 0


def rank_value(values, fraction):
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(fraction * len(ordered)))] if ordered else None


def run_wall(run, jobs):
    """Seconds from the run's start to the last required check that finished, or None."""
    ends = [when(job["completed_at"]) for job in jobs if job["name"] in REQUIRED and job.get("completed_at")]
    return (max(ends) - when(run["run_started_at"])).total_seconds() if ends else None


def required_of(name):
    """The required context a job's name belongs to: itself, or the sharded whole it is a part of ("lumilang documents: part 2")."""
    return next((context for context in REQUIRED if name == context or name.startswith(context + ":")), None)


def week_figures(run_list, jobs_list):
    """(wall of each run, {required context: wall of its slowest part in each run}): a sharded context's own job only aggregates."""
    walls = [wall for wall in (run_wall(run, jobs) for run, jobs in zip(run_list, jobs_list)) if wall is not None]
    per_job = {}
    for jobs in jobs_list:
        parts, whole = {}, {}
        for job in jobs:
            context = required_of(job["name"])
            if context:
                kept = whole if job["name"] == context else parts
                kept.setdefault(context, [])
                if job.get("completed_at") and real_work(job):
                    kept[context].append(secs(job))
        for context in {*parts, *whole}:
            seconds = parts[context] if context in parts else whole[context]   # an aggregate beside parts that did nothing is no sample
            if seconds:
                per_job.setdefault(context, []).append(max(seconds))
    return walls, per_job


def risers(run_list, jobs_list, before):
    """The five steps whose median rose most against `before`, each with the first pull request over it."""
    times = [step_times(jobs) for jobs in jobs_list]
    now_median = medians(times)
    rise = sorted(((now_median[key] - before[key], key) for key in now_median if key in before), reverse=True)[:5]
    out = []
    for delta, key in rise:
        if delta <= 0:
            break
        first = next((run for run, took in reversed(list(zip(run_list, times)))
                      if took.get(key, 0) - before[key] >= SLOWER_SECONDS and took.get(key, 0) >= before[key] * SLOWER_RATIO), None)
        who = (f"#{first['pull_requests'][0]['number']}" if first and first.get("pull_requests")
               else (first or {}).get("display_title", "no single run"))
        out.append(f"- {key[0]} / {key[1]}: +{delta:.0f} s (median {now_median[key]:.0f} s), first over it: {who}")
    return out


def week_text(walls, per_job, rise, last_slow):
    median_wall, slow_wall = rank_value(walls, 0.5), rank_value(walls, 0.9)
    lines = [f"Pull-request runs: {len(walls)}; wall (start to the last required check) median_wall {median_wall:.0f} s, "
             f"slow_wall {slow_wall:.0f} s; the week before slow_wall {last_slow:.0f} s." if walls and last_slow else
             f"Pull-request runs: {len(walls)}; wall median_wall {median_wall} s, slow_wall {slow_wall} s.", "",
             "| job | median_wall s | slow_wall s | runs |", "|---|---|---|---|"]
    lines += [f"| {job} | {rank_value(seconds, 0.5)} | {rank_value(seconds, 0.9)} | {len(seconds)} |" for job, seconds in sorted(per_job.items())]
    lines += ["", "Steps that rose most against the week before:", *(rise or ["- none rose"]),
              "", "The pre-push gate's slow_wall is read in a lab (localgate's timing line), not here."]
    return "\n".join(lines), slow_wall


def report_week(dry_run):
    end = now()
    this_week = runs("pull_request", end - datetime.timedelta(days=DAYS), end, 150)
    last_week = runs("pull_request", end - datetime.timedelta(days=2 * DAYS), end - datetime.timedelta(days=DAYS), 150)
    this_jobs, last_jobs = jobs_of(this_week), jobs_of(last_week)
    walls, per_job = week_figures(this_week, this_jobs)
    last_walls, _unused = week_figures(last_week, last_jobs)
    last_slow = rank_value(last_walls, 0.9)
    text, slow_wall = week_text(walls, per_job, risers(this_week, this_jobs, medians(step_times(jobs) for jobs in last_jobs)), last_slow)
    notify = slow_wall is not None and (slow_wall > WALL_LIMIT_SECONDS or (last_slow and slow_wall > last_slow * WEEK_RISE))
    title = f"CI time, week {end.isocalendar().week}"
    print(f"{title} [{LABEL}]{' (owner notified)' if notify else ''}\n{text}")
    if dry_run:
        return 0
    same = [issue for issue in api(f"/repos/{slug()}/issues?state=open&labels={LABEL}") if issue["title"] == title]
    if same:
        write_api(f"/repos/{slug()}/issues/{same[0]['number']}/comments", {"body": text})
    else:
        owner = assignees(slug().split("/")[0]) if notify else []
        write_api(f"/repos/{slug()}/issues", {"title": title, "body": text, "labels": [LABEL], "assignees": owner})
    return 0


def fake_job(name, steps, conclusion="success"):
    base = "2026-10-14T10:00:00Z"
    return {"name": name, "conclusion": conclusion, "started_at": base, "completed_at": "2026-10-14T10:05:00Z",
            "steps": [{"name": "Should this job do real work (CI-9)", "conclusion": "success",
                       "started_at": base, "completed_at": base}] +
                     [{"name": name, "conclusion": "success", "started_at": base,
                       "completed_at": f"2026-10-14T10:{took // 60:02d}:{took % 60:02d}Z"} for name, took in steps]}


def selftest():
    bad = []

    def check(label, ok):
        print(("ok   " if ok else "FAIL ") + label)
        bad.extend([] if ok else [label])
    main = medians([step_times([fake_job("logic", [("a", 30), ("b", 5)])]) for _ in range(3)])
    check("a step +20 s and +50 % over main's median is named",
          findings({("logic", "a"): 50}, main) == ["logic / a: 50 s against main's median 30 s (+20 s)"])
    check("a step +65 s on a 15 s median is named (#2120's case)", len(findings({("logic", "a"): 95}, {("logic", "a"): 15})) == 1)
    check("+20 s but under +50 % is not named", findings({("logic", "a"): 50}, {("logic", "a"): 40}) == [])
    check("+50 % but under +20 s is not named", findings({("logic", "b"): 9}, main) == [])
    check("a new step over 10 s is named, one under it is not",
          len(findings({("logic", "c"): 11}, main)) == 1 and findings({("logic", "c"): 10}, main) == [])
    parts = [fake_job("lumilang documents: part 1", [("a", 30)]), fake_job("lumilang documents", [("a", 1)]), fake_job("probe logic and board data: part 2", [("a", 30)])]
    parts[0]["completed_at"], parts[1]["completed_at"], parts[2]["completed_at"] = "2026-10-14T10:03:00Z", "2026-10-14T10:00:05Z", "2026-10-14T10:02:00Z"
    check("a sharded context's figure is its slowest part, not its aggregate job, and a name that only starts alike is no part",
          week_figures([], [parts])[1] == {"lumilang documents": [180], "probe logic and board data": [120]} and required_of("probe (esp32)") == "probe (esp32)"
          and required_of("probe (esp32s3)") == "probe (esp32s3)" and required_of("lumilang documentsX") is None)
    idle_part = dict(parts[0], steps=[parts[0]["steps"][0]], name="lumilang documents: part 2")
    check("a run whose parts all did nothing gives no sample, and the aggregate alone still does",
          week_figures([], [[idle_part, parts[1]]])[1] == {} and week_figures([], [[parts[1]]])[1] == {"lumilang documents": [5]})
    check("a sharded context's steps are keyed by the context, each by its slowest part",
          step_times([fake_job("lumilang documents: part 1", [("a", 30)]), fake_job("lumilang documents: part 2", [("a", 1)])]) ==
          {("lumilang documents", "Should this job do real work (CI-9)"): 0, ("lumilang documents", "a"): 30})
    idle = {"name": "x", "conclusion": "success", "steps": [{"name": "Should this job do real work (CI-9)", "conclusion": "success",
            "started_at": "2026-10-14T10:00:00Z", "completed_at": "2026-10-14T10:00:00Z"}]}
    check("a job that did no real work gives no sample", step_times([idle]) == {})
    check("shadow mode never fails", verdict(["x"], False, False) == "neutral")
    check("blocking fails a finding, the owner's label lifts it, no finding passes",
          (verdict(["x"], True, False), verdict(["x"], True, True), verdict([], True, False)) == ("failure", "success", "success"))
    events = [{"event": "labeled", "label": {"name": OVERRIDE}, "actor": {"login": "someone"}}]
    check("a label applied by anyone but the owner is no override", not owner_override(7, lambda _path: events))
    print("\nci_time selftest: " + ("ok" if not bad else f"{len(bad)} failed"))
    return 1 if bad else 0


def main(argv):
    parser = argparse.ArgumentParser(prog="ci_time.py", description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    status = sub.add_parser("status", help="the CI time check for one finished pull-request run")
    status.add_argument("run_id")
    status.add_argument("--blocking", action="store_true", help="fail on a finding (after the shadow week)")
    status.add_argument("--dry-run", action="store_true", help="print, write nothing")
    week = sub.add_parser("week", help="the weekly CI time issue")
    week.add_argument("--dry-run", action="store_true", help="print, write nothing")
    sub.add_parser("selftest", help="every rule shown able to fail")
    args = parser.parse_args(argv)
    if args.command == "selftest":
        return selftest()
    try:
        return report_status(args.run_id, args.blocking, args.dry_run) if args.command == "status" else report_week(args.dry_run)
    except CannotAsk as error:
        print(f"ci_time: GitHub not read (exit 2, no result): {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
