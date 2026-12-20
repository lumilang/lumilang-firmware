#!/usr/bin/env python3
"""
cibudget - hold CI to its time budget, its scope and its declared value.

`check` reads .github/workflows/*.yml, tools/localgate.py, .github/ci-checks.yml
(the register: budgets and every check's declared value) and .github/ci-baseline.json
(what is over today, a ratchet), and fails when:
  - a job has no timeout-minutes, or one at or under the time budget: the timeout is the hang guard
    and sits above the budget, so a slow job is reported by `measure` and never killed for it;
  - a step's ci_par --timeout is not 60 s under the step's own timeout (the job's when it has none): the step
    would be killed before ci_par names the command that ran out, and its log would end without it;
  - a `run:` step is in neither the register nor the baseline (a new check must declare
    what it catches, evidence it ever did, its cost, an owner, a review date);
  - a declared check's evidence date or review has lapsed;
  - the register's checks are not in step order (two new checks then merge clean, CI-40);
  - a run step globs a growing set (lumilang/examples/* ...) without the shared example set (representative.json),
    unless its `if:` holds it to the scheduled run;
  - a disabled step or "temporarily" carries no `until YYYY-MM-DD`, or the date has passed;
  and warns (an annotation, exit 0) for every `until`, `review by` or `legacy_until` date within 7 days, in the
  workflows, the register, the baseline and requirements/;
  - a baselined item is gone or fixed: the baseline must shrink with it (`record`).
`measure` asks GitHub for the last 30 finished pull-request runs of build.yml (7 days), takes each job's
newest N runs where its CI-9 gate let it do real work (job-seconds: the newest N runs where every
job did), prints seconds per job and job-seconds per run, and fails when a job's median is over the
wall budget (or over its baseline +10%) or the run's job-seconds exceed theirs; these are WARNINGS (an annotation and an
`OVER BUDGET` line, exit 0), never a failure or a kill. Fewer than N
real samples is reported as insufficient, not failed, and `--record` keeps that baseline.
Job-seconds are runner-seconds (a `heavy` job holds two); real CPU is not in the API.
A `parallel:` member's wall is mostly its siblings' load, so its cost_s is held to its CPU instead: every job
with a block runs its steps through CPU_SHELL, which logs `ci-cpu <sha12 of the script> <user> <sys>`, and
`measure` maps the sha to the member's `run` in build.yml. A member with no such line (its `run` holds
`${{ }}`, which the runner expands first) is reported, not judged. `check` fails a job with a block and another shell.
`measure` exits 0 on a budget breach (reported, never enforced) and 2 when GitHub cannot be read, which is no result.
`measure --record` lowers each figure it measured lower and keeps the rest; it never raises one.
`record` rewrites the baseline from the tree, refusing any raise. `selftest`.

    python3 tools/cibudget.py check             seconds, no network; runs in `logic`
    python3 tools/cibudget.py measure [--runs N] [--record]   `gh` or GH_TOKEN; ci-budget.yml
    python3 tools/cibudget.py record [--init]
    python3 tools/cibudget.py selftest

@req CI-23
@req CI-24
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import statistics
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import yaml

import ci_workflow
import test_baseline_merge
from github_api import CannotAsk, api, slug

ROOT = Path(__file__).resolve().parent.parent
REGISTER = ".github/ci-checks.yml"
BASELINE = ".github/ci-baseline.json"
GATE_STEP = "Should this job do real work"
LOOKBACK = 30
WINDOW_DAYS = 7
GATE_FILES = [".github/workflows/build.yml", "tools/localgate.py"]
SETUP_USES = ("actions/checkout", "actions/setup-", "actions/cache", "actions/upload-artifact",
              "actions/download-artifact", "./.github/actions/")
STOPGAP = re.compile(r"(?i)\btemporar(?:y|ily)\b|\bstopgap\b|^\s*if:\s*(?:\$\{\{\s*)?false\b")
UNTIL = re.compile(r"\buntil (\d{4}-\d{2}-\d{2})\b")
DATED = re.compile(r"\b(?:until |review by )(\d{4}-\d{2}-\d{2})\b|\blegacy_until\": \"(\d{4}-\d{2}-\d{2})")
WARN_DAYS = 7
EVIDENCE = re.compile(r"^(?:.*#\d+.*|none yet, review by (\d{4}-\d{2}-\d{2}))$")
# The runner splits this with .NET's rules, not a shell's: single quotes are literal there, and so are braces but {0}.
CPU_SHELL = r'bash --noprofile --norc -c "TIMEFORMAT=ci-cpu\ $(sha256sum $1 | cut -c1-12)\ %3U\ %3S; time bash -e $1" ci-cpu {0}'
CPU_LINE = re.compile(r"\bci-cpu ([0-9a-f]{12}) (\d+\.\d+) (\d+\.\d+)\s*$", re.M)


def today():
    return datetime.date.fromisoformat(os.environ.get("CIBUDGET_TODAY") or datetime.date.today().isoformat())


def day(s):
    return datetime.date.fromisoformat(str(s))


def steps(wf):
    """(job id, step key, step) for every step, a `parallel:` block's too; key is the name, else the first line of run."""
    for jid, job in wf["jobs"].items():
        for step in ci_workflow.steps(job):
            key = step.get("name") or (step.get("run") or step.get("uses") or "?").strip().splitlines()[0][:80]
            yield jid, key, step


def run_steps(wf):
    return [(f"{j}/{k}", st) for j, k, st in steps(wf)
            if "run" in st or not str(st.get("uses", "")).startswith(SETUP_USES)]


def gate_findings(files):
    """Keys (file: stripped line) of every disabled/temporary marker, and its `until` date or None."""
    out = {}
    for path, text in files.items():
        for line in text.splitlines():
            if STOPGAP.search(line):
                m = UNTIL.search(line)
                out[f"{path}: {line.strip()[:70]}"] = m.group(1) if m else None
    return out


def scheduled_only(st):
    """True when a step's `if:` requires the scheduled run: off the pull-request path (CI-24)."""
    cond = str(st.get("if", ""))
    return "||" not in cond and bool(re.search(r"github\.event_name\s*==\s*'schedule'", cond))


def scope_hits(wf, reg):
    pats = [re.compile(p) for p in reg["budget"]["growing"]]
    sets = reg["budget"]["ci_set_files"]
    hits = []
    for key, st in run_steps(wf):
        if scheduled_only(st):
            continue
        text = st.get("run", "")
        if any(p.search(text) for p in pats) and not any(s in text for s in sets):
            hits.append(key)
    return sorted(hits)


def members(workflow):
    """{step name: run} of every `parallel:` member: the steps whose CPU, not wall, is held to cost_s."""
    return {ci_workflow.step_key(member): member.get("run", "") for job in workflow["jobs"].values()
            for top in ci_workflow.blocks(job) for member in top.get("parallel", []) if "run" in member}


def shell_findings(workflow):
    """A job with a `parallel:` block whose members would log no CPU."""
    return [f"job {job_id} has a `parallel:` block and its defaults.run.shell is not cibudget.CPU_SHELL"
            for job_id, job in workflow["jobs"].items() if any("parallel" in top for top in ci_workflow.blocks(job))
            and job.get("defaults", {}).get("run", {}).get("shell") != CPU_SHELL]


def script_sha(run):
    """The sha12 CPU_SHELL prints: the runner writes a step's `run` to its script file as it stands."""
    return hashlib.sha256(run.encode()).hexdigest()[:12]


def cpu_samples(log, by_sha):
    """{step name: user+sys seconds} of one job log's `ci-cpu` lines."""
    return {by_sha[match[1]]: round(float(match[2]) + float(match[3]))
            for match in CPU_LINE.finditer(log) if match[1] in by_sha}


def timeout_findings(workflow, register):
    """The hang guard (CI-23): every job has a timeout-minutes, and it is above the time budget, so a slow job is reported by
    `measure` and never killed for it. A timeout at or under the budget is a budget in disguise."""
    budget_minutes = register["budget"]["job_wall_s"] // 60
    bad = []
    for job_id, job in workflow["jobs"].items():
        minutes = job.get("timeout-minutes")
        if minutes is None:
            bad.append(f"job {job_id} has no timeout-minutes: set a hang guard above the {budget_minutes} min budget")
        elif minutes <= budget_minutes:
            bad.append(f"job {job_id} timeout is {minutes} min, at or under the {budget_minutes} min time budget: it is a hang guard, so set it above (a slow job is reported, never killed)")
    return bad


PAR_TIMEOUT = re.compile(r"\bci_par\.py\b[^\n]*?--timeout[ =](\d+(?:\.\d+)?)")
PAR_MARGIN = 60   # what ci_par needs after its own stop to print the stopped command's name and output


def par_timeout_findings(workflow):
    """A step's ci_par --timeout ends before the step's own timeout-minutes (the job's when it has none), by PAR_MARGIN: else the
    step is killed first, and its log ends with no line naming the command that ran out (#3741: poolsweep under a 900 s ci_par
    timeout in a 10 min step)."""
    bad = []
    for job_id, job in workflow["jobs"].items():
        for step in ci_workflow.steps(job):
            minutes = step.get("timeout-minutes", job.get("timeout-minutes"))
            for match in PAR_TIMEOUT.finditer(str(step.get("run", ""))):
                if minutes is not None and float(match[1]) > minutes * 60 - PAR_MARGIN:
                    bad.append(f"step {job_id}/{ci_workflow.step_key(step)}: ci_par --timeout {match[1]} s is not {PAR_MARGIN} s under "
                               f"its {minutes} min timeout: the step is killed before ci_par names what ran out")
    return bad


def declared_findings(reg, keys, now):
    bad, b = [], reg["budget"]
    for c in reg["checks"]:
        k = c["step"]
        miss = [f for f in ("catches", "evidence", "cost_s", "owner", "reviewed") if not c.get(f)]
        if k not in keys:
            bad.append(f"declared check {k} is not a step in build.yml")
        elif miss:
            bad.append(f"check {k} declares no {', '.join(miss)}")
        else:
            bad += evidence_findings(k, c, b["review_days"], now)
    names = [check["step"] for check in reg["checks"]]
    unsorted = [name for before, name in zip(names, names[1:]) if name < before]
    if unsorted:
        bad.append(f"check {unsorted[0]} is out of step order: keep {REGISTER} sorted, so two new checks merge clean (CI-40)")
    return bad


def tier_of(step):
    """Where a step runs today, from its `if:`: post-merge (not on a pull request), nightly (a schedule only) or gate."""
    cond = str(step.get("if", ""))
    if "github.event_name != 'pull_request'" in cond or "github.event_name == 'push'" in cond:
        return "post-merge"
    return "nightly" if "schedule" in cond and "pull_request" not in cond else "gate"


def tier_findings(workflow, register):
    """CI-23: every declared check names its tier (where it runs today, equal to what build.yml does) and, to move it, a
    `target` tier; the register's `tiers` says how a failure in each comes back. Nothing is dropped by being moved."""
    tiers = register.get("tiers")
    if not tiers:
        return []
    by_key = {f"{job}/{key}": step for job, key, step in steps(workflow)}
    bad = []
    for check in register["checks"]:
        name, tier, target = check["step"], check.get("tier"), check.get("target")
        if tier not in tiers:
            bad.append(f"check {name} has no tier (one of {', '.join(tiers)})")
        elif name in by_key and tier_of(by_key[name]) != tier:
            bad.append(f"check {name} says tier {tier}, build.yml runs it as {tier_of(by_key[name])}: change one")
        if target is not None and (target not in tiers or target == tier):
            bad.append(f"check {name} has target {target}: a different tier of {', '.join(tiers)}")
    return bad


def evidence_findings(k, c, review_days, now):
    m = EVIDENCE.match(str(c["evidence"]))
    if not m:
        return [f"check {k}: evidence is a PR/issue ref (#123) or 'none yet, review by YYYY-MM-DD', not {c['evidence']!r}"]
    bad = []
    if m.group(1) and day(m.group(1)) < now:
        bad.append(f"check {k}: caught nothing and its review date {m.group(1)} has passed: show a catch, or remove or demote it")
    if (now - day(c["reviewed"])).days > review_days:
        bad.append(f"check {k}: last reviewed {c['reviewed']}, over {review_days} days ago")
    return bad


def ratchet(name, now, held, keys, why):
    """New items fail with `why`; held items that are gone fail until `record` drops them."""
    return [f"{name} {k}: {why}" for k in sorted(set(now) - set(held))] + \
           [f"baselined {name} {k} is fixed or gone: `record`" for k in sorted(set(held) - set(keys))]


def stopgap_findings(files, base, now):
    bad, legacy = [], set(base["stopgaps"])
    found = gate_findings(files)
    for k, until in sorted(found.items()):
        if until and day(until) < now:
            bad.append(f"stopgap expired {until}: {k}")
        elif not until and k not in legacy:
            bad.append(f"disabled/temporary without `until YYYY-MM-DD` (and the requirement): {k}")
        elif not until and day(base["legacy_until"]) < now:
            bad.append(f"legacy stopgap past {base['legacy_until']}: re-enable or date it: {k}")
    return bad + [f"baselined stopgap is gone: `record`: {k}" for k in sorted(legacy - set(found))]


def expiring(texts, now):
    """One line per dated hold that ends within WARN_DAYS, from today on (an earlier date is a finding elsewhere)."""
    out = set()
    for path, text in texts.items():
        for line in text.splitlines():
            for found in DATED.finditer(line):
                date = found.group(1) or found.group(2)
                left = (day(date) - now).days
                if 0 <= left <= WARN_DAYS:
                    out.add(f"{path} ends in {left} day(s), {date}: {line.strip()[:70]}")
    return sorted(out)


def static_findings(wf, files, reg, base, req_text, now):
    """Every way the tree breaks the budget, scope, value or expiry rules; [] means clean."""
    keys = {k for k, _ in run_steps(wf)}
    declared = {c["step"] for c in reg["checks"]}
    hits = scope_hits(wf, reg)
    sets = ", ".join(reg["budget"]["ci_set_files"])
    return (timeout_findings(wf, reg)
            + declared_findings(reg, keys, now)
            + tier_findings(wf, reg)
            + ratchet("step", keys - declared, base["undeclared"], keys,
                      f"has no declared value: add it to {REGISTER} (catches, evidence, cost_s, owner, reviewed)")
            + [f"step {k} is declared now: drop it from the baseline (`record`)" for k in sorted(set(base["undeclared"]) & declared)]
            + ratchet("unbounded step", hits, base["scope"], hits, f"reads a growing set; run the listed set ({sets}) plus what the diff touches")
            + stopgap_findings(files, base, now)
            + shell_findings(wf)
            + par_timeout_findings(wf))


def load(root):
    workflow = ci_workflow.load(root)
    files = {p: (root / p).read_text() for p in GATE_FILES if (root / p).exists()}
    for p in sorted((root / ".github/workflows").glob("*.yml")):
        files.setdefault(str(p.relative_to(root)), p.read_text())
    reg = yaml.safe_load((root / REGISTER).read_text())
    base = json.loads((root / BASELINE).read_text())
    req = (root / "requirements/CI-23.md").read_text()
    return workflow, files, reg, base, req


def dated_texts(root, files):
    """Everything a hold's date can sit in: the workflows, the register, the baseline and the requirements."""
    paths = [REGISTER, BASELINE, *(str(entry.relative_to(root)) for entry in sorted((root / "requirements").glob("*.md")))]
    return {**files, **{path: (root / path).read_text() for path in paths}}


def print_tiers(root):
    """Every declared check with its tier, target and how a failure there comes back (markdown, for a review)."""
    _, _, register, _, _ = load(root)
    print("| check | tier | target | declared s | a failure comes back as |", "|---|---|---|---|---|", sep="\n")
    for check in register["checks"]:
        print(f"| {check['step']} | {check.get('tier', '?')} | {check.get('target', '')} | {check['cost_s']} | {register.get('tiers', {}).get(check.get('target') or check.get('tier'), '?')} |")
    return 0


def cmd_check(root):
    wf, files, reg, base, req = load(root)
    bad = static_findings(wf, files, reg, base, req, today())
    warn = expiring(dated_texts(root, files), today())
    n = len(run_steps(wf))
    print(f"cibudget: {len(wf['jobs'])} jobs, {n} steps, {len(reg['checks'])} declared, "
          f"{len(base['undeclared'])} undeclared (baseline), {len(base['scope'])} unbounded, "
          f"{len(base['stopgaps'])} undated stopgaps, {len(bad)} findings")
    for line in bad:
        print("  FAIL", line)
    for line in warn:
        print(f"::warning title=A dated hold ends within {WARN_DAYS} days::{line}" if os.environ.get("GITHUB_ACTIONS") else f"  WARN {line}")
    summary([f"WARN {line}" for line in warn])
    return 1 if bad else 0


def current(root):
    wf, files, reg, base, _ = load(root)
    declared = {c["step"] for c in reg["checks"]}
    return {
        "undeclared": sorted({k for k, _ in run_steps(wf)} - declared),
        "scope": scope_hits(wf, reg),
        "stopgaps": sorted(k for k, u in gate_findings(files).items() if not u),
    }, base


def cmd_record(root, init):
    now, base = current(root)
    for k in ("undeclared", "scope", "stopgaps"):
        new = set(now[k]) - set(base[k])
        if new and not init:
            sys.exit(f"record refuses to add {k}: {sorted(new)[:3]}; fix them (declare, bound, date)")
    base.update(now)
    (root / BASELINE).write_text(dump(base))
    return 0


def dump(base):
    return json.dumps(base, indent=1) + "\n"


def actions_api(path):
    return api(f"/repos/{slug()}/actions/{path}")


def fetch_runs(get):
    """Jobs of the last LOOKBACK finished pull-request runs of the last WINDOW_DAYS, newest first."""
    since = (today() - datetime.timedelta(days=WINDOW_DAYS)).isoformat()
    # The listing sometimes answers with runs weeks old (1 in 12 on 2026-10-05); the window is checked here too.
    q = f"workflows/build.yml/runs?event=pull_request&status=completed&per_page={LOOKBACK}&created=%3E%3D{since}"
    runs = sorted((r for r in get(q)["workflow_runs"] if r["conclusion"] in ("success", "failure") and r["created_at"] >= since),
                  key=lambda r: r["created_at"], reverse=True)
    with ThreadPoolExecutor(5) as ex:
        return list(ex.map(lambda r: get(f"runs/{r['id']}/jobs?per_page=100")["jobs"], runs))


def job_log(job_id):
    return api(f"/repos/{slug()}/actions/jobs/{job_id}/logs", text=True)


def read_runs(runs_per_job, get=actions_api, log=job_log, parallel=None, walls=None):
    """measured() of the recent runs and {member: [CPU seconds]} from the logs of the jobs sampled that hold one of
    `parallel`; CannotAsk for anything GitHub did not answer, never a budget result."""
    parallel, sampled, cpu = parallel or {}, [], {}
    by_sha = {script_sha(run): name for name, run in parallel.items()}
    try:
        runs = fetch_runs(get)
        note_walls(walls, runs, runs_per_job)
        wall, total, step = measured(runs, runs_per_job, sampled)
        wanted = [(job["id"], job.get("run_id")) for job in sampled if any(job_step["name"] in parallel for job_step in job["steps"])]
    except (KeyError, TypeError, ValueError) as e:
        raise CannotAsk(f"the Actions API answered in a shape this does not read: {e!r}") from e
    if not wall:
        raise CannotAsk(f"none of the {len(total)} runs has a finished job")
    longest = {}   # (run, member) -> the most CPU a job of that run logged: the other parts of a sharded job skipped the member
    with ThreadPoolExecutor(5) as pool:
        for (_job_id, run_id), text in zip(wanted, pool.map(log, [job_id for job_id, _run_id in wanted])):
            for name, seconds in cpu_samples(text, by_sha).items():
                longest[run_id, name] = max(longest.get((run_id, name), 0), seconds)
    for (_run_id, name), seconds in longest.items():
        cpu.setdefault(name, []).append(seconds)
    return wall, total, step, cpu


def secs(x):
    f = lambda t: datetime.datetime.fromisoformat(t.replace("Z", "+00:00"))
    return int((f(x["completed_at"]) - f(x["started_at"])).total_seconds())


# Steps the runner reports for a job that did nothing: a `parallel:` block whose every step was skipped still
# reports "Parallel group" a success, and a job with no CI-9 gate step whose every step skipped did no work either.
BOOKKEEPING = ("Set up job", "Complete job", "Parallel group")


def real_work(job):
    """False when no step after the job's CI-9 gate step (or after setup, in a job without one) ran: it built
    nothing, so it is no sample."""
    names = [st["name"] for st in job.get("steps", [])]
    gate = next((i for i, x in enumerate(names) if x.startswith(GATE_STEP)), -1)
    return any(st.get("conclusion") in ("success", "failure")
               for st in job.get("steps", [])[gate + 1:] if st["name"] not in BOOKKEEPING)


def run_wall(jobs):
    """Seconds from the first job of a run being created to the last finishing (a skipped job is no work), or None."""
    done = [j for j in jobs if j.get("completed_at") and j.get("created_at") and j["conclusion"] in ("success", "failure")]
    if not done:
        return None
    parse = lambda t: datetime.datetime.fromisoformat(t.replace("Z", "+00:00"))
    return int((max(parse(j["completed_at"]) for j in done) - min(parse(j["created_at"]) for j in done)).total_seconds())


def note_walls(walls, runs, n):
    """Append the wall of each run, newest first, to `walls` (when given) until it holds n."""
    if walls is not None:
        walls.extend([w for w in map(run_wall, runs) if w is not None][:n])


def measured(runs, n, sampled=None):   # namecheck: ok `n` of the unchanged body
    """({job: [seconds of its newest n real-work runs]}, [job-seconds of the newest n runs where every job did real
    work], {step: [seconds]}); a job seen only idle maps to [], a skipped or cancelled job is not seen. `sampled`
    collects the jobs whose steps were taken."""
    wall, total, step = {}, [], {}
    for jobs in runs:
        done = [j for j in jobs if j["conclusion"] in ("success", "failure") and j.get("completed_at")]
        busy = [j for j in done if real_work(j)]
        slowest = {}   # a sharded job's parts each report every step, all but one skipped: a step is the longest of them
        for j in done:
            got = wall.setdefault(j["name"], [])
            if j in busy and len(got) < n:
                got.append(max(secs(j), 0))
                step_samples(j, slowest)
                if sampled is not None:
                    sampled.append(j)
        keep_longest(step, slowest)
        if len(busy) == len(done) and len(total) < n:
            total.append(sum(max(secs(j), 0) * (2 if "heavy" in j.get("labels", []) else 1) for j in done))
    return wall, total, step


def keep_longest(step, slowest):
    """Append each step's longest time in one run to its samples."""
    for name, seconds in slowest.items():
        step.setdefault(name, []).append(seconds)


def step_samples(job, step):
    for st in job.get("steps", []):
        if st.get("completed_at") and st.get("started_at"):
            step[st["name"]] = max(step.get(st["name"], 0), secs(st))


def wall_findings(med, wall, reg, base):
    """Findings over jobs with enough real-work samples; a baselined job is stale only when no run has it at all."""
    b, bad = reg["budget"], []
    for k, m in sorted(med.items()):
        held = base["wall_s"].get(k)
        if held is None and m > b["job_wall_s"]:
            bad.append(f"job '{k}' took {m} s (median of {len(wall[k])}), over the {b['job_wall_s']} s budget")
        elif held is not None and m > held * (1 + b["tolerance"]):
            bad.append(f"job '{k}' took {m} s, its baseline is {held} s")
        elif held is not None and m <= b["job_wall_s"]:
            bad.append(f"job '{k}' took {m} s, within budget: drop it from the baseline (`measure --record`)")
    return bad + [f"baselined job '{k}' is in none of these runs" for k in sorted(set(base["wall_s"]) - set(wall))]


def cost_findings(step, register, cpu, parallel):
    """A declared check over its cost_s: a `parallel:` member by its CPU, any other step by its wall."""
    bad = []
    for check in register["checks"]:
        name = check["step"].split("/", 1)[1]
        samples, unit = (cpu.get(name), " of CPU") if name in parallel else (step.get(name), "")
        median = int(statistics.median(samples)) if samples else None
        if median is not None and median > check["cost_s"] * (1 + register["budget"]["tolerance"]) + 5:
            bad.append(f"check {check['step']} took {median} s{unit}, declared cost {check['cost_s']} s")
    return bad


def run_wall_findings(walls, reg, n):
    """CI-23: a pull-request run, end to end, stays within `budget.run_wall_s` (the median of the newest n); no baseline, no tolerance."""
    limit = reg["budget"].get("run_wall_s")
    if not limit or len(walls) < n:
        return []
    median = int(statistics.median(walls))
    return [f"a pull-request run took {median} s end to end (median of {len(walls)}), over the {limit} s budget"] if median > limit else []


def cpu_notes(step, register, cpu, parallel):
    """The members that ran and logged no CPU: reported, never judged by their (contended) wall."""
    notes = []
    for check in register["checks"]:
        name = check["step"].split("/", 1)[1]
        if name in parallel and step.get(name) and not cpu.get(name):
            why = "its run holds ${{ }}" if "${{" in parallel[name] else "no ci-cpu line in its logs"
            notes.append(f"check {check['step']}: a parallel member with no CPU sample ({why}), not judged")
    return notes


def measure_findings(wall, total, step, reg, base, n, cpu=None, parallel=None):   # namecheck: ok names of the unchanged body; renamed in its directory pass
    """(findings, {job: median} of jobs with n real samples, run median or None when under n full runs)."""
    b = reg["budget"]
    med = {k: int(statistics.median(v)) for k, v in wall.items() if len(v) >= n}
    t = int(statistics.median(total)) if len(total) >= n else None
    bad = wall_findings(med, wall, reg, base)
    if t is not None and t > max(b["run_job_s"], base["run_job_s"] * (1 + b["tolerance"])):
        bad.append(f"a run held {t} job-seconds, budget {b['run_job_s']}, baseline {base['run_job_s']}")
    return bad + cost_findings(step, reg, cpu or {}, parallel or {}), med, t


def recorded(base, med, t, wall, limit, init):
    """The baseline's wall_s and run_job_s after `--record`: each figure lowered to what was measured, never raised
    (but by --init); a job under budget leaves it, an insufficiently sampled one keeps its figure."""
    low = (lambda old, new: new) if init else min
    wall_s = {k: v for k, v in base["wall_s"].items() if k in wall and k not in med}
    wall_s.update({k: low(base["wall_s"].get(k, m), m) for k, m in med.items() if m > limit})
    return {"wall_s": wall_s, "run_job_s": base["run_job_s"] if t is None else low(base["run_job_s"], t)}


def summary(lines):
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(os.environ["GITHUB_STEP_SUMMARY"]).open("a") as fh:
            fh.write("\n".join(lines) + "\n")


def cmd_measure(root, n, record, init=False):
    reg = yaml.safe_load((root / REGISTER).read_text())
    base = json.loads((root / BASELINE).read_text())
    parallel = members(ci_workflow.load(root))
    try:
        walls = []
        wall, total, step, cpu = read_runs(n, parallel=parallel, walls=walls)
    except CannotAsk as e:
        msg = f"cibudget: CI time not measured (exit 2, not a budget result): {e}"
        print(msg, file=sys.stderr)
        summary([msg])
        return 2
    bad, med, t = measure_findings(wall, total, step, reg, base, n, cpu, parallel)   # namecheck: ok names of the unchanged body
    bad += run_wall_findings(walls, reg, n)
    budget = lambda k: base["wall_s"].get(k, reg["budget"]["job_wall_s"])
    rows = [f"| {k} | {m} | {max(wall[k])} | {budget(k)} |" for k, m in sorted(med.items(), key=lambda kv: -kv[1])]
    rows += [f"| {k} | insufficient samples ({len(v)} of {n} real-work runs) | | {budget(k)} |"
             for k, v in sorted(wall.items()) if k not in med]
    run = (f"{t}" if t is not None else f"insufficient samples ({len(total)} of {n} runs where every job did real work)")
    out = [f"CI time per job over its last {n} real-work runs (CI-9 gate) among the last {LOOKBACK} pull-request runs of build.yml",
           "", "| job | median s | worst s | budget s |", "|---|---|---|---|", *rows, "",
           f"run wall, end to end (median of {len(walls)}): {int(statistics.median(walls)) if walls else 'none'} s, budget {reg['budget'].get('run_wall_s', 'none')} s",
           f"job-seconds per run (median): {run}, budget {reg['budget']['run_job_s']}, baseline {base['run_job_s']}",
           *[f"NOTE {x}" for x in cpu_notes(step, reg, cpu, parallel)], *[f"OVER BUDGET {x}" for x in bad]]
    print("\n".join(out))
    summary(out)
    for line in bad if os.environ.get("GITHUB_ACTIONS") else ():
        print(f"::warning title=CI time over its budget (reported, never enforced)::{line}")
    if record:
        base.update(recorded(base, med, t, wall, reg["budget"]["job_wall_s"], init))
        (root / BASELINE).write_text(dump(base))
        return 0
    return 0   # over a time budget is reported and warned about, never a failure (CI-23); `check` holds the hang guard


REG = {"budget": {"job_wall_s": 240, "run_job_s": 1200, "tolerance": 0.1, "review_days": 180,
                  "growing": [r"lumilang/examples/\*"], "ci_set_files": ["ci-set.txt"]},
       "checks": [{"step": "a/ok", "catches": "x", "evidence": "none yet, review by 2027-01-01",
                   "cost_s": 5, "owner": "me", "reviewed": "2026-10-01"}]}
WF = {"jobs": {"a": {"timeout-minutes": 12, "steps": [{"name": "ok", "run": "true"}, {"uses": "actions/checkout@v4"}]}}}   # namecheck: ok the selftest fixture's names, unchanged
BASE = {"legacy_until": "2026-10-11", "undeclared": [], "scope": [], "stopgaps": [], "wall_s": {}, "run_job_s": 0}
NOW = datetime.date(2026, 10, 4)


def static_case(mut=None, files=None, base=None, req=""):
    w, r, b = (json.loads(json.dumps(x)) for x in (WF, REG, BASE))
    if mut:
        mut(w, r, b)
    return static_findings(w, files or {}, r, base or b, req, NOW)


def add_step(w, name="new", text="true"):
    w["jobs"]["a"]["steps"].append({"name": name, "run": text})


def selftest_static():
    cases = [
        ("clean", None, 0), ("no timeout", lambda w, r, b: w["jobs"]["a"].pop("timeout-minutes"), "no timeout"),
        ("timeout at the budget", lambda w, r, b: w["jobs"]["a"].update({"timeout-minutes": 4}), "at or under the 4 min"),   # namecheck: ok the selftest fixture's names, unchanged
        ("timeout above the budget is a hang guard", lambda w, r, b: w["jobs"]["a"].update({"timeout-minutes": 12}), 0),   # namecheck: ok the selftest fixture's names, unchanged
        ("undeclared new step", lambda w, r, b: add_step(w), "no declared value"),
        ("baselined step gone", lambda w, r, b: b["undeclared"].append("a/gone"), "fixed or gone"),
        ("evidence lapsed", lambda w, r, b: r["checks"][0].update(evidence="none yet, review by 2026-09-01"), "review date"),
        ("evidence not a ref", lambda w, r, b: r["checks"][0].update(evidence="it is useful"), "evidence is"),
        ("no owner", lambda w, r, b: r["checks"][0].update(owner=""), "declares no owner"),
        ("checks out of order", lambda workflow, register, baseline: register["checks"].insert(0, dict(register["checks"][0], step="b/z")), "out of step order"),
        ("review stale", lambda w, r, b: r["checks"][0].update(reviewed="2026-01-01"), "reviewed"),
        ("glob", lambda w, r, b: (add_step(w, "g", "for f in lumilang/examples/*/x.json; do :; done"), b["undeclared"].append("a/g")), "growing set"),
        ("glob, scheduled", lambda w, r, b: (add_step(w, "g", "x lumilang/examples/*"), b["undeclared"].append("a/g"),
                                             w["jobs"]["a"]["steps"][-1].update({"if": "github.event_name == 'schedule'"})), 0),
        ("glob, schedule or more", lambda w, r, b: (add_step(w, "g", "x lumilang/examples/*"), b["undeclared"].append("a/g"),
                                                    w["jobs"]["a"]["steps"][-1].update({"if": "github.event_name == 'schedule' || x"})), "growing set"),
        ("glob via set", lambda w, r, b: (add_step(w, "g", "cat ci-set.txt lumilang/examples/*"), b["undeclared"].append("a/g")), 0),
        ("scope baseline fixed", lambda w, r, b: b["scope"].append("a/ok"), "fixed or gone"),
        ("ci_par outlasts its step", lambda workflow, register, baseline: workflow["jobs"]["a"]["steps"][0].update(
            {"timeout-minutes": 10, "run": "python3 tools/ci_par.py -j 1 --timeout 900 \\\n  'true'"}), "killed before ci_par"),
        ("ci_par outlasts its job", lambda workflow, register, baseline: workflow["jobs"]["a"]["steps"][0].update(run="tools/ci_par.py --timeout=720 true"),
         "not 60 s under its 12 min"),
        ("ci_par at its step's timeout", lambda workflow, register, baseline: workflow["jobs"]["a"]["steps"][0].update(
            {"timeout-minutes": 10, "run": "python3 tools/ci_par.py --timeout 600 true"}), "killed before ci_par"),
        ("ci_par under its step", lambda workflow, register, baseline: workflow["jobs"]["a"]["steps"][0].update(
            {"timeout-minutes": 10, "run": "python3 tools/ci_par.py --timeout 540 true"}), 0),
    ]
    for name, mut, want in cases:
        got = static_case(mut)
        assert (not got) if want == 0 else any(want in g for g in got), f"{name}: wanted {want!r}, got {got}"


def selftest_tiers():
    """A check with no tier, one that says gate while build.yml runs it after the merge, and a target equal to its tier fail."""
    register = json.loads(json.dumps(REG))
    register["tiers"] = {"gate": "a red check", "post-merge": "an issue"}
    workflow = {"jobs": {"a": {"steps": [{"name": "ok", "run": "true", "if": "github.event_name != 'pull_request'"}]}}}
    assert any("no tier" in x for x in tier_findings(workflow, register))
    register["checks"][0]["tier"] = "gate"
    assert any("runs it as post-merge" in x for x in tier_findings(workflow, register))
    register["checks"][0]["tier"] = "post-merge"
    assert not tier_findings(workflow, register)
    register["checks"][0]["target"] = "post-merge"
    assert any("a different tier" in x for x in tier_findings(workflow, register))


def selftest_stopgaps():
    sg = lambda text, b=None: static_case(files={"f.yml": text}, base=b)
    assert any("without `until" in g for g in sg("# disabled temporarily"))
    assert any("expired" in g for g in sg("# temporarily until 2026-10-01"))
    assert not sg("# temporarily until 2026-10-20")
    legacy = dict(BASE, stopgaps=["f.yml: # disabled temporarily"])
    assert not sg("# disabled temporarily", legacy)
    assert any("past" in g for g in sg("# disabled temporarily", dict(legacy, legacy_until="2026-10-01")))
    assert any("gone" in g for g in sg("nothing", legacy))
    # The rule must not match its own description (the cibudget step and its @req line), yet a real stopgap still does.
    assert not STOPGAP.search("      - name: Job time, scope, declared value and dated-hold expiry (cibudget)")
    assert not STOPGAP.search("      # @req CI-23 - seconds: job timeouts, unbounded steps, undeclared checks, dated-hold expiry.")
    assert STOPGAP.search("    # A stopgap until 2026-10-22 (CI-23): x")


def selftest_expiry():
    """A hold ending in 3 days warns, one in 10 or already past does not (past is a finding of its own)."""
    texts = lambda *dates: {"f.yml": "\n".join(f"# a stopgap until {date} (CI-23)" for date in dates)}
    assert len(expiring(texts("2026-10-07"), NOW)) == 1 and "3 day(s)" in expiring(texts("2026-10-07"), NOW)[0]
    assert not expiring(texts("2026-10-14"), NOW) and not expiring(texts("2026-10-01"), NOW)
    assert expiring(texts("2026-10-04"), NOW) and expiring(texts("2026-10-11"), NOW) and not expiring(texts("2026-10-12"), NOW)
    assert expiring({"b.json": '{"legacy_until": "2026-10-06"}'}, NOW) and expiring({"c.yml": "evidence: none yet, review by 2026-10-05"}, NOW)


def fake_job(name, secs_, heavy=False, gate=None):
    """gate: None (no CI-9 gate step), "run", "idle" (run=false), "failure" (logic or validate failed) or "skipped"
    (no gate step, and every step skipped by its own `if:`)."""
    ok = {"name": "ok", "conclusion": "skipped" if gate in ("idle", "failure", "skipped") else "success",
          "started_at": "2026-10-04T10:00:00Z", "completed_at": "2026-10-04T10:00:09Z"}
    pre = [{"name": f"{GATE_STEP} (CI-9)", "conclusion": "failure" if gate == "failure" else "success"}] \
        if gate in ("run", "idle", "failure") else []
    return {"name": name, "conclusion": "failure" if gate == "failure" else "success", "started_at": "2026-10-04T10:00:00Z",
            "created_at": "2026-10-04T10:00:00Z", "completed_at": f"2026-10-04T10:{secs_ // 60:02d}:{secs_ % 60:02d}Z", "labels": ["heavy"] if heavy else [],
            "steps": [{"name": "Set up job", "conclusion": "success"}, *pre, ok, {"name": "Parallel group", "conclusion": "success"},
                      {"name": "Complete job", "conclusion": "success"}]}


def selftest_measure():
    find = lambda runs, base, reg=REG: measure_findings(*measured(runs, len(runs)), reg, base, len(runs))[0]
    slow = [[fake_job("j", 300), fake_job("k", 10)]] * 3
    bad = find(slow, BASE)
    assert any("'j' took 300" in x for x in bad) and not any("'k'" in x for x in bad), bad
    assert any("job-seconds" in x for x in find([[fake_job("j", 100, True)] * 7] * 3, BASE))
    held = dict(BASE, wall_s={"j": 300}, run_job_s=700)
    assert not find(slow, held)
    assert any("baseline is 300" in x for x in find([[fake_job("j", 400)]] * 3, held))
    assert any("within budget" in x for x in find([[fake_job("j", 100)]] * 3, held))
    walls = []
    note_walls(walls, [[fake_job("j", 300), fake_job("k", 10)]] * 4, 3)
    assert walls == [300] * 3, walls
    four = dict(REG, budget=dict(REG["budget"], run_wall_s=240))
    assert any("300 s end to end" in x for x in run_wall_findings(walls, four, 3))
    assert not run_wall_findings([200] * 3, four, 3) and not run_wall_findings(walls, REG, 3) and not run_wall_findings([300], four, 3)
    dear = json.loads(json.dumps(REG))
    dear["checks"][0]["cost_s"] = 1
    assert any("declared cost" in x for x in find([[fake_job("a", 10)]], BASE, dear))
    assert not any("declared cost" in x for x in find([[fake_job("a", 10)]], BASE))


def selftest_real_work():
    """A job the CI-9 gate kept idle is no sample: it neither lowers a baseline nor counts toward a run's total."""
    held = dict(BASE, wall_s={"j": 300}, run_job_s=700)
    idle, real = [[fake_job("j", 9, gate="idle")]] * 3, [[fake_job("j", 300, gate="run")]] * 3
    wall, total, _ = measured(idle + [[fake_job("j", 9, gate="failure")]] + real, 3)
    assert wall == {"j": [300] * 3} and total == [300] * 3, (wall, total)
    bad, med, t = measure_findings(wall, total, {}, REG, held, 3)
    assert not bad and med == {"j": 300} and t == 300, bad
    wall, total, _ = measured(idle + real[:2], 3)
    bad, med, t = measure_findings(wall, total, {}, REG, held, 3)
    assert not bad and not med and t is None, (bad, med, t)
    assert measured([[fake_job("j", 300, gate="run"), fake_job("k", 9, gate="idle")]], 1)[1] == []
    # an all-skipped `parallel:` block still reports "Parallel group" a success; no gate step and nothing ran is idle too
    assert measured([[fake_job("j", 8, gate="skipped")]] + real, 3)[0] == {"j": [300] * 3}
    assert measured([[fake_job("j", 9)]], 1)[0] == {"j": [9]}
    base = dict(BASE, wall_s={"j": 300, "k": 500, "gone": 400, "thin": 400}, run_job_s=700)
    got = recorded(base, {"j": 100, "k": 600}, 900, {"j": [], "k": [], "thin": []}, 240, False)
    assert got == {"wall_s": {"thin": 400, "k": 500}, "run_job_s": 700}, got
    assert recorded(base, {"k": 600}, 900, {"k": []}, 240, True) == {"wall_s": {"k": 600}, "run_job_s": 900}


def selftest_unread():
    """Every way GitHub fails to answer is CannotAsk (exit 2), never a breach (exit 1) or a traceback."""
    def gh_missing(path):
        raise CannotAsk("gh is not installed, and no GH_TOKEN")
    run = {"workflow_runs": [{"id": 1, "conclusion": "success", "created_at": today().isoformat()}]}
    nameless = {k: v for k, v in fake_job("j", 9).items() if k != "name"}
    cases = {"no gh, no token": gh_missing,
             "403 body": lambda p: {"message": "Resource not accessible by integration"},
             "no finished run": lambda p: {"workflow_runs": [{"id": 1, "conclusion": "cancelled"}]},
             "only stale runs": lambda p: ({"workflow_runs": [{"id": 1, "conclusion": "success", "created_at": "2026-09-19T00:00:00Z"}]}
                                           if p.startswith("workflows/") else {"jobs": [fake_job("j", 9)]}),
             "job shape": lambda p: run if p.startswith("workflows/") else {"jobs": [nameless]},
             "no finished job": lambda p: run if p.startswith("workflows/") else {"jobs": [{"conclusion": "skipped"}]}}
    for name, get in cases.items():
        try:
            read_runs(5, get)
        except CannotAsk:
            continue
        raise AssertionError(f"{name}: read as a measurement")
    ok = lambda p: run if p.startswith("workflows/") else {"jobs": [fake_job("j", 300)]}
    assert read_runs(5, ok)[0] == {"j": [300]}


def selftest_cpu():
    """A contended member passes on its CPU, a regressed one fails, one whose run holds ${{ }} is reported."""
    register = json.loads(json.dumps(REG))
    register["checks"][0]["cost_s"] = 9
    member, wall = {"ok": "true\n"}, {"ok": [40]}
    assert not cost_findings(wall, register, {"ok": [8]}, member)
    assert any("30 s of CPU" in x for x in cost_findings(wall, register, {"ok": [30]}, member))
    assert any("took 40 s," in x for x in cost_findings(wall, register, {}, {}))
    expanded = {"ok": "echo ${{ github.sha }}\n"}
    assert not cost_findings(wall, register, {}, expanded) and "${{ }}" in cpu_notes(wall, register, {}, expanded)[0]
    sha = script_sha("true\n")
    log = (f"2026-10-22T09:00:00.1Z   shell: {CPU_SHELL}\n"
           f"2026-10-22T09:00:09.2Z ci-cpu {sha} 7.512 0.488\n2026-10-22T09:00:09.3Z ci-cpu 0123456789ab 1.000 0.000\n")
    assert cpu_samples(log, {sha: "ok"}) == {"ok": 8}
    run = {"workflow_runs": [{"id": 1, "conclusion": "success", "created_at": today().isoformat()}]}
    get = lambda path: run if path.startswith("workflows/") else {"jobs": [dict(fake_job("j", 60), id=7)]}
    assert read_runs(1, get, {7: log}.get, member)[3] == {"ok": [8]}
    skipped = log.replace("7.512 0.488", "0.100 0.000")
    parts = lambda path: run if path.startswith("workflows/") else {"jobs": [dict(fake_job("j: part 1", 60), id=7, run_id=1), dict(fake_job("j: part 2", 60), id=8, run_id=1)]}
    assert read_runs(1, parts, {7: log, 8: skipped}.get, member)[3] == {"ok": [8]}, "a member the other parts skipped is not a 0 s sample"
    short, long_ = fake_job("j: part 2", 60), fake_job("j: part 1", 60)
    short["steps"][1]["completed_at"] = "2026-10-04T10:00:01Z"
    assert measured([[short, long_]], 1)[2]["ok"] == [9], "a step is its slowest part's"
    blocked = {"jobs": {"a": {"steps": [{"parallel": [{"name": "ok", "run": "true\n"}]}]}}}
    assert shell_findings(blocked) and not shell_findings({"jobs": {"a": dict(blocked["jobs"]["a"], defaults={"run": {"shell": CPU_SHELL}})}})
    selftest_cpu_shell()


def selftest_cpu_shell():
    """CPU_SHELL as the runner starts it (shlex splits it as .NET does): the line `measure` reads, the step's status."""
    import shlex
    import subprocess
    import tempfile
    with tempfile.TemporaryDirectory() as directory:
        script = Path(directory) / "step.sh"
        for body, status in (("true\n", 0), ("false\necho never\n", 1)):
            script.write_text(body)
            done = subprocess.run(shlex.split(CPU_SHELL.replace("{0}", str(script))), capture_output=True, text=True)
            assert done.returncode == status and not done.stdout, (body, done)
            assert cpu_samples(done.stderr, {script_sha(body): "ok"}).keys() == {"ok"}, done.stderr


def selftest():
    selftest_static()
    selftest_tiers()
    selftest_stopgaps()
    selftest_expiry()
    selftest_measure()
    selftest_real_work()
    selftest_unread()
    selftest_cpu()
    test_baseline_merge.main()
    print("cibudget selftest: ok")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["check", "measure", "record", "selftest", "tiers"])
    ap.add_argument("--runs", type=int, default=5, help=f"measure: real-work runs per job, of the last {LOOKBACK} pull-request runs (default 5)")
    ap.add_argument("--record", action="store_true", help="measure: lower each baseline figure measured lower; never raises one")
    ap.add_argument("--init", action="store_true", help="record / measure --record: first baseline only; may add or raise")
    ap.add_argument("--root", default=str(ROOT))
    a = ap.parse_args()
    root = Path(a.root)
    if a.cmd == "selftest":
        return selftest()
    if a.cmd == "tiers":
        return print_tiers(root)
    if a.cmd == "check":
        return cmd_check(root)
    if a.cmd == "record":
        return cmd_record(root, a.init)
    return cmd_measure(root, a.runs, a.record, a.init)


if __name__ == "__main__":
    sys.exit(main())
