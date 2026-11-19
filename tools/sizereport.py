#!/usr/bin/env python3
"""sizereport - one size report comment per pull request, current for its head: what the change moves against main. @req CAP-9 @req CI-52

    sizereport.py report --figures DIR [--main FILE] --head SHA --base SHA [--pr N --comment] [--format human|json]
                                                        what moved against main's figures; --comment writes the PR's one comment
    sizereport.py publish --figures DIR [--previous FILE] --sha SHA --out FILE
                                                        main: the figures every pull request compares with (artifact size-figures)
    sizereport.py base-run --sha SHA [--exclude-run ID] this run's main base, and the main run whose figures it compares with (waits for a base main is still building)
    sizereport.py read PR [--format human|json]         the PR's report as the comment holds it, and whether it is current
    sizereport.py selftest

The comment starts `<!-- size-report head=<PR head> base=<main sha> -->`, then a fenced JSON block
{"schema": 1, "head", "base", "figures_at", "measured", "not_measured", "changes", "problems"} and a short table. Only what
moved is listed: a chip in `measured` with no entry in `changes` did not change; a chip CI did not measure is in
`not_measured` with the reason. `base` is the main commit CI merged the head onto; `figures_at` the main commit whose
published figures it was compared with (a pull request waits up to WAIT_SECONDS for main's run of `base` to publish; they differ
when it had not by then: rerun the `size report` job once it has). The rule on totals only: a `lumilang` or `lvgl` flash raise over FLASH_GO_BYTES on any chip needs
the `flash-go` label and a `Cause:` line in the PR body. Per-part entries never fail. Until the per-file baselines go
(QUALITY-GATES.md), a broken rule is reported, not failed. The schema lives in tools/sizerecords.py.
"""
import argparse
import json
import os
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sizerecords  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
SCHEMA = 1
MARKER = "<!-- size-report head={head} base={base} -->"
MARKER_LINE = re.compile(r"^<!-- size-report head=([0-9a-f]{40}) base=(\S+) -->")
JSON_BLOCK = re.compile(r"^```json\n(.*?)\n```$", re.M | re.S)
ARTIFACT = "size-figures"
FLASH_GO_BYTES = 256       # the owner's line; prgate's `measured flash` row reads it from here
GATED = ("lumilang", "lvgl")
GO_LABEL = "flash-go"
COMMENT_LIMIT = 60000      # GitHub refuses a comment past 65536 characters
SKIPPED = "CI-9: the diff reaches nothing this image reads, so its leg did not build it"
NO_FIGURES = "its leg left no figures: the build or the measure failed, or the job was cancelled"
NO_MAIN_FIGURE = "main has no published figures for this image"
OLD_MAIN_FIGURE = "main's figure for this image is from {sha}: its leg left none at the published commit, so a change is not read against it"
MAIN_EVENTS = ("push", "schedule", "workflow_dispatch")
WAIT_SECONDS, WAIT_STEP = 240, 15   # a pull request waits this long for main's run of its base to publish; main's run takes about 8 minutes


def load_figures(directory):
    """(measured chips, skipped chips, records) of every leg's file under directory."""
    measured, skipped, records = [], [], []
    for path in sorted(Path(directory).glob("*.json")) if directory and Path(directory).is_dir() else []:
        data = json.loads(path.read_text())
        measured += data.get("measured", [])
        skipped += data.get("skipped", "").split()
        records += data.get("records", [])
    return measured, [chip for chip in skipped if chip not in measured], records


# --- comparing -----------------------------------------------------------------------------------------------------

def key_of(row):
    return row["chip"], row["metric"], row.get("part")


def changes(records, base_records, chips):
    """The records of chips that moved against base_records: a new part's base is 0, a part gone has head 0."""
    head = {key_of(row): row["head"] for row in records if row["chip"] in chips}
    base = {key_of(row): row["head"] for row in base_records if row["chip"] in chips}
    moved = []
    for key in sorted(set(head) | set(base), key=str):
        now, was = head.get(key, 0), base.get(key, 0)
        if now != was:
            chip, metric, part = key
            moved.append(sizerecords.record(chip, metric, now, part=part, base=was))
    return sizerecords.order(moved)


def main_figures(main, measured):
    """(the measured chips main has a figure for at its published commit, {chip: why not}): an older figure is no reference."""
    at = (main or {}).get("at", {})
    unread = {chip: NO_MAIN_FIGURE if chip not in at else OLD_MAIN_FIGURE.format(sha=at[chip][:12])
              for chip in measured if at.get(chip) != (main or {}).get("sha")}
    return [chip for chip in measured if chip not in unread], unread


def build_report(figures, main, head, base, expected=sizerecords.CHIPS):
    """The report: what moved, chip by chip, against main's published figures (None: none could be found)."""
    measured, skipped, records = figures
    not_measured = {chip: SKIPPED for chip in skipped}
    not_measured.update({chip: NO_FIGURES for chip in expected if chip not in measured and chip not in not_measured})
    compared, unread = main_figures(main, measured)
    not_measured.update(unread)
    return {"schema": SCHEMA, "head": head, "base": base, "figures_at": (main or {}).get("sha"),
            "measured": sorted(compared, key=_chip_order), "not_measured": dict(sorted(not_measured.items())),
            "changes": changes(records, (main or {}).get("records", []), set(compared)), "notes": [], "problems": []}


def _chip_order(chip):
    return (sizerecords.CHIPS.index(chip) if chip in sizerecords.CHIPS else len(sizerecords.CHIPS), chip)


def cause_lines(body):
    return [line.strip() for line in (body or "").splitlines() if line.strip().lower().startswith("cause:")]


def gate(report, labels, body):
    """The totals rule: a lumilang or lvgl raise over FLASH_GO_BYTES on a chip needs the go label and a `Cause:` line."""
    problems = []
    raised = [row for row in report["changes"] if row["metric"] in GATED and "part" not in row and row["delta"] > FLASH_GO_BYTES]
    for row in raised:
        missing = [what for what, ok in ((f"the `{GO_LABEL}` label", GO_LABEL in labels), ("a `Cause:` line in the body", cause_lines(body)))
                   if not ok]
        if missing:
            problems.append(f"{row['chip']} {row['metric']} {row['delta']:+} B is over {FLASH_GO_BYTES} B and needs " + " and ".join(missing))
    problems += [f"{chip}: {why}" for chip, why in report["not_measured"].items() if why == NO_FIGURES]
    return problems


def base_notes(report):
    """What the comparison could not be: said in the comment, never a failure (main publishes from its next run on)."""
    if report["figures_at"] is None:
        return ["base unavailable: main has published no size figures yet (each main run publishes them), so nothing was compared"]
    if report["figures_at"] != report["base"]:
        return [f"compared with main at {report['figures_at'][:12]}, not the merge base {report['base'][:12]}: main's run for it "
                "had not published yet; rerun the `size report` job once it has"]
    return []


# --- the comment ---------------------------------------------------------------------------------------------------

def comment_body(report):
    """The marker, the JSON block and the table; parts cut largest-delta-last when the comment would be too long."""
    shown, cut = dict(report), 0
    while True:
        body = _body(shown, cut)
        parts = [row for row in shown["changes"] if "part" in row]
        if len(body) <= COMMENT_LIMIT or not parts:
            return body
        smallest = min(parts, key=lambda row: abs(row["delta"]))
        shown = {**shown, "changes": [row for row in shown["changes"] if row is not smallest]}
        cut += 1


def compact(data):
    """JSON with one key, and one record of a list, per line: short to read, and a diff names the record that moved."""
    def value(item):
        if isinstance(item, list) and item and isinstance(item[0], dict):
            return "[\n  " + ",\n  ".join(json.dumps(row) for row in item) + "\n ]"
        return json.dumps(item)
    return "{\n" + ",\n".join(f" {json.dumps(key)}: {value(item)}" for key, item in data.items()) + "\n}"


def _body(report, cut):
    data = {**report, **({"parts_cut": cut} if cut else {})}
    totals = sum("part" not in row for row in report["changes"])
    lines = [MARKER.format(head=report["head"], base=report["base"] or "none"),
             f"**size report** for `{report['head'][:8]}` against main `{(report['figures_at'] or 'none')[:8]}`: "
             f"{totals} total(s) and {len(report['changes']) - totals} part(s) moved on {len(report['measured'])} measured image(s) "
             f"(edited in place on every push; `python3 tools/sizereport.py read <pr>`)", "",
             "```json", compact(data), "```", ""]
    if report["changes"]:
        lines.append(sizerecords.render(report["changes"]))
    else:
        lines.append("Nothing moved on any measured image.")
    lines += [""] + [f"- {chip} not measured: {why}" for chip, why in report["not_measured"].items()]
    lines += [f"- {note}" for note in report.get("notes", [])]
    lines += [f"- **{problem}**" for problem in report["problems"]]
    if cut:
        lines.append(f"- {cut} part entries with the smallest deltas were cut to fit a comment; the job summary has them all")
    return "\n".join(lines)


def parse_comment(body):
    """The report a size report comment holds, or None when body is not one."""
    found = MARKER_LINE.match(body or "")
    block = JSON_BLOCK.search(body or "")
    if not found or not block:
        return None
    report = json.loads(block.group(1))
    return report if report.get("schema") == SCHEMA and report.get("head") == found.group(1) else None


def newest_report(bodies):
    """The newest size report among comment bodies, oldest first, or None."""
    for body in reversed(list(bodies)):
        report = parse_comment(body)
        if report:
            return report
    return None


def ours(api, path):
    found, page = [], 1
    while True:
        batch = api(f"{path}?per_page=100&page={page}") or []
        found += [comment for comment in batch if MARKER_LINE.match(comment.get("body") or "")]
        if len(batch) < 100:
            return sorted(found, key=lambda comment: comment["id"])
        page += 1


def write_comment(api, repository, number, body):
    """One comment per pull request, edited in place: two jobs that raced to create it leave the oldest."""
    path = f"repos/{repository}/issues/{number}/comments"
    found = ours(api, path)
    if not found:
        api(path, "POST", {"body": body})
        found = ours(api, path)
    for extra in found[1:]:
        api(f"repos/{repository}/issues/comments/{extra['id']}", "DELETE")
    if found:
        api(f"repos/{repository}/issues/comments/{found[0]['id']}", "PATCH", {"body": body})


def rest_client():
    """(api, repository): ciwatch's REST helper (gh where it is on PATH, else $GH_TOKEN) and this run's repository."""
    import ciwatch
    return ciwatch.api, os.environ.get("GITHUB_REPOSITORY") or ciwatch.DEFAULT_REPOSITORY


def command_report(arguments):
    main = json.loads(Path(arguments.main).read_text()) if arguments.main and Path(arguments.main).is_file() else None
    report = build_report(load_figures(arguments.figures), main, arguments.head, arguments.base)
    api = repository = None
    labels, body = [], ""
    if arguments.pr:
        api, repository = rest_client()
        pull = api(f"repos/{repository}/pulls/{arguments.pr}")
        labels, body = [label["name"] for label in pull.get("labels", [])], pull.get("body") or ""
    report["problems"], report["notes"] = gate(report, labels, body), base_notes(report)
    text = comment_body(report)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as summary:
            summary.write("### Size report (CAP-9)\n\n" + _body(report, 0).split("\n", 1)[1] + "\n")
    if arguments.comment and arguments.pr:
        write_comment(api, repository, arguments.pr, text)
    print(json.dumps(report, indent=1) if arguments.format == "json" else text)
    for problem in report["problems"]:
        print(f"::warning::size report: {problem}")
    return 0


def command_publish(arguments):
    measured, _, records = load_figures(arguments.figures)
    previous = json.loads(Path(arguments.previous).read_text()) if arguments.previous and Path(arguments.previous).is_file() else {}
    at = {chip: arguments.sha for chip in measured}
    for chip, sha in previous.get("at", {}).items():
        if chip not in at:   # a leg this push left no figures for keeps its older figure at its older sha; reports do not read against it
            at[chip] = sha
            records += [row for row in previous.get("records", []) if row["chip"] == chip]
    figures = {"schema": SCHEMA, "sha": arguments.sha, "at": dict(sorted(at.items())), "records": sizerecords.order(records)}
    Path(arguments.out).parent.mkdir(parents=True, exist_ok=True)
    Path(arguments.out).write_text(json.dumps(figures, indent=0))
    print(f"published the figures of {len(at)} image(s) at {arguments.sha[:12]}: "
          + ", ".join(f"{chip} at {sha[:8]}" for chip, sha in figures["at"].items()))
    return 0


def figures_runs(api, repository, sha=None):
    """(run id, head sha) of main runs holding an unexpired size-figures artifact, newest first; of `sha` alone if given."""
    found = []
    for artifact in (api(f"repos/{repository}/actions/artifacts?name={ARTIFACT}&per_page=50") or {}).get("artifacts", []):
        run = artifact.get("workflow_run") or {}
        if artifact.get("expired") or run.get("head_branch") != "main" or (sha and run.get("head_sha") != sha):
            continue
        found.append((run["id"], run["head_sha"]))
    return found


def building(api, repository, sha):
    """True while main's `build` run of sha is queued or running: it will publish sha's figures when it ends."""
    runs = (api(f"repos/{repository}/actions/runs?head_sha={sha}&branch=main&event=push&per_page=10") or {}).get("workflow_runs", [])
    return any(run.get("name") == "build" and run.get("status") != "completed" for run in runs)


def wait_for_base(api, repository, base, pause=time.sleep):
    """Seconds waited for main's figures of `base`: only while its run is still building, and for at most WAIT_SECONDS."""
    waited = 0
    while waited < WAIT_SECONDS and not figures_runs(api, repository, base) and building(api, repository, base):
        pause(WAIT_STEP)
        waited += WAIT_STEP
    return waited


def command_base_run(arguments):
    """`base=` the main commit this run's tree sits on (a pull request's merge commit's first parent, ci_when.merged_onto),
    and `run=`, `at=` the main run whose figures to compare with: the base's own, else the newest published. A pull request
    waits for the base's own while main is still building it: its first minutes after a merge would otherwise compare with
    an older commit and charge the pull request what merged between."""
    import ci_when
    base = ci_when.merged_onto(arguments.sha)
    api, repository = rest_client()
    if base != arguments.sha:
        wait_for_base(api, repository, base)
    runs = [run for run in figures_runs(api, repository, base) + figures_runs(api, repository)
            if str(run[0]) != str(arguments.exclude_run)]
    print(f"base={base}")
    if runs:
        print(f"run={runs[0][0]}\nat={runs[0][1]}")
    else:
        print("::warning::size report: main has no unexpired size-figures artifact", file=sys.stderr)
    return 0


def command_read(arguments):
    api, repository = rest_client()
    pull = api(f"repos/{repository}/pulls/{arguments.pr}")
    found = ours(api, f"repos/{repository}/issues/{arguments.pr}/comments")
    report = newest_report(comment["body"] for comment in found)
    state = {"pr": arguments.pr, "pr_head": pull["head"]["sha"], "current": bool(report) and report["head"] == pull["head"]["sha"],
             "report": report}
    if arguments.format == "json":
        print(json.dumps(state, indent=1))
    elif not report:
        print(f"#{arguments.pr}: no size report comment")
    else:
        print(f"#{arguments.pr}: size report for {report['head'][:8]} ({'current' if state['current'] else 'STALE: the head is ' + state['pr_head'][:8]})")
        print(sizerecords.render(report["changes"]) if report["changes"] else "nothing moved")
        for problem in report["problems"]:
            print(f"- {problem}")
    return 0 if state["current"] else 1


# --- selftest ------------------------------------------------------------------------------------------------------

HEAD, BASE, OLDER = "a" * 40, "b" * 40, "c" * 40


def _figures(chip, lumilang_engine=22899, lvgl_label=4000, extra=None):
    rows = sizerecords.part_records(chip, "lumilang", {"lumilang.c": lumilang_engine, "lumilang_words.c": 8560, **(extra or {})})
    rows += sizerecords.part_records(chip, "lvgl", {"widget-label": lvgl_label})
    return rows + [sizerecords.record(chip, "flash", 2_000_000 + lumilang_engine + lvgl_label)]


class FakeApi:
    def __init__(self, comments=()):
        self.comments, self.writes = [dict(comment) for comment in comments], []

    def __call__(self, path, method="GET", data=None):
        if method == "GET":
            return list(self.comments)
        self.writes.append((method, path))
        if method == "POST":
            self.comments.append({"id": 100 + len(self.comments), "body": data["body"]})
        if method == "PATCH":
            next(comment for comment in self.comments if path.endswith(f"/{comment['id']}"))["body"] = data["body"]
        if method == "DELETE":
            self.comments = [comment for comment in self.comments if not path.endswith(f"/{comment['id']}")]
        return None


SELF_MAIN = {"sha": BASE, "at": {"esp32s3": BASE, "esp32p4": BASE}, "records": _figures("esp32s3") + _figures("esp32p4")}


def selftest_report():
    """(the made-up report, the comparison and gate cases)."""
    main = SELF_MAIN
    head = (["esp32s3", "esp32p4"], ["esp32c3-4mb"], _figures("esp32s3", lumilang_engine=23300, extra={"lumilang_new.inc": 40}) + _figures("esp32p4"))
    report = build_report(head, main, HEAD, BASE, expected=["esp32s3", "esp32p4", "esp32c3-4mb", "esp32-4mb"])
    moved = {(row["chip"], row["metric"], row.get("part")): row for row in report["changes"]}
    over = gate(report, [], "")
    allowed = gate(report, [GO_LABEL], "body\nCause: CAP-9: a new part\n")
    return {**report, "problems": over}, [
        ("only what moved is listed", set(moved) == {("esp32s3", "lumilang", None), ("esp32s3", "lumilang", "lumilang.c"),
                                                     ("esp32s3", "lumilang", "lumilang_new.inc"), ("esp32s3", "flash", None)}),
        ("a new part's base is 0", moved[("esp32s3", "lumilang", "lumilang_new.inc")]["base"] == 0),
        ("a chip that did not move is measured, not listed", "esp32p4" in report["measured"]
         and not any(row["chip"] == "esp32p4" for row in report["changes"])),
        ("a skipped leg says why", report["not_measured"]["esp32c3-4mb"] == SKIPPED),
        ("a leg with no figures says so", report["not_measured"]["esp32-4mb"] == NO_FIGURES),
        ("a lumilang raise over 256 B needs the label and a Cause: line", any("esp32s3 lumilang +441 B" in line and GO_LABEL in line
                                                                            and "Cause:" in line for line in over)),
        ("with both it passes", not any("lumilang" in line for line in allowed)),
        ("a raise of 256 B passes", not gate(build_report((["esp32s3"], [], _figures("esp32s3", lumilang_engine=23155)), main, HEAD, BASE, ["esp32s3"]), [], "")),
        ("a part delta never fails", not gate(build_report((["esp32s3"], [], _figures("esp32s3", lumilang_engine=23199,
                                                                                   extra={"lumilang_words.c": 8260})), main, HEAD, BASE, ["esp32s3"]), [], "")),
        ("an inexact base is said, not failed", any("not the merge base" in line for line in base_notes(build_report(
            head, {**main, "sha": OLDER}, HEAD, BASE))) and not [line for line in gate(build_report(head, {**main, "sha": OLDER},
                                                                                             HEAD, BASE), [], "") if "merge base" in line]),
        ("no main figures is a note, not a problem", base_notes(build_report(head, None, HEAD, BASE))[0].startswith("base unavailable")
         and not [line for line in gate(build_report(head, None, HEAD, BASE), [], "") if "base" in line]),
        ("a chip whose main figure is from an older push is not compared, and says so", _older_chip(head, main)),
    ]


def _older_chip(head, main):
    """esp32p4's main figure carried from an older push (its leg left none): the head is not read against it; esp32s3's is."""
    report = build_report(head, {**main, "at": {"esp32s3": BASE, "esp32p4": OLDER}}, HEAD, BASE)
    return (report["measured"] == ["esp32s3"] and report["not_measured"]["esp32p4"] == OLD_MAIN_FIGURE.format(sha=OLDER[:12])
            and not any(row["chip"] == "esp32p4" for row in report["changes"]))


def selftest_wait():
    """wait_for_base: while main builds the base, until its figures appear, never longer than WAIT_SECONDS, never for a base no run builds."""
    def waited(appears_after, running=True):
        polls, pauses = [], []

        def api(path):
            if "actions/artifacts" in path:
                polls.append(path)
                found = len(polls) > appears_after
                return {"artifacts": [{"expired": False, "workflow_run": {"id": 7, "head_branch": "main", "head_sha": BASE}}] if found else []}
            return {"workflow_runs": [{"name": "build", "status": "in_progress" if running else "completed"}]}
        return wait_for_base(api, "o/r", BASE, pause=pauses.append), pauses
    return [
        ("a base already published is not waited for", waited(0) == (0, [])),
        ("a base main is still building is waited for until its figures appear", waited(2) == (2 * WAIT_STEP, [WAIT_STEP, WAIT_STEP])),
        ("a base whose run has ended without figures is not waited for", waited(99, running=False) == (0, [])),
        ("the wait ends at WAIT_SECONDS", waited(999)[0] == WAIT_SECONDS),
    ]


def selftest_comment(report):
    """The comment's cases: its round trip and the one comment per pull request."""
    body = comment_body(report)
    fake = FakeApi([{"id": 5, "body": "unrelated"}])
    write_comment(fake, "o/r", 7, body)
    write_comment(fake, "o/r", 7, body.replace(HEAD, "d" * 40))
    raced = FakeApi([{"id": 9, "body": body}, {"id": 11, "body": body}])
    write_comment(raced, "o/r", 7, body)
    return [
        ("the comment round-trips", parse_comment(body) == report),
        ("the newest comment of several is read", newest_report(["x", body, body.replace(HEAD, "d" * 40)])["head"] == "d" * 40),
        ("one comment per PR, edited in place", [method for method, _ in fake.writes] == ["POST", "PATCH", "PATCH"]
         and len([comment for comment in fake.comments if MARKER_LINE.match(comment["body"])]) == 1 and "d" * 40 in fake.comments[-1]["body"]),
        ("a raced duplicate is deleted, the oldest kept", raced.writes == [("DELETE", "repos/o/r/issues/comments/11"),
                                                                          ("PATCH", "repos/o/r/issues/comments/9")]),
        ("a long comment cuts the smallest parts and says so", _cuts(report)),
        ("not a size report is None", parse_comment("<!-- ciwatch head=x -->") is None),
    ]


def selftest():
    report, cases = selftest_report()
    cases += selftest_comment(report) + selftest_wait()
    bad = [name for name, ok in cases if not ok]
    for name in bad:
        print(f"BAD {name}")
    print(f"sizereport selftest: {len(cases) - len(bad)}/{len(cases)} ok")
    return 1 if bad else 0


def _cuts(report):
    global COMMENT_LIMIT
    saved, COMMENT_LIMIT = COMMENT_LIMIT, len(comment_body(report)) - 10
    try:
        body = comment_body(report)
        return "parts_cut" in body and len(body) <= COMMENT_LIMIT and '"lumilang_new.inc"' not in body
    finally:
        COMMENT_LIMIT = saved


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    report = commands.add_parser("report")
    report.add_argument("--figures", required=True)
    report.add_argument("--main")
    report.add_argument("--head", required=True)
    report.add_argument("--base", required=True)
    report.add_argument("--pr", type=int)
    report.add_argument("--comment", action="store_true")
    report.add_argument("--format", choices=("human", "json"), default="human")
    publish = commands.add_parser("publish")
    publish.add_argument("--figures", required=True)
    publish.add_argument("--previous")
    publish.add_argument("--sha", required=True)
    publish.add_argument("--out", required=True)
    base_run = commands.add_parser("base-run")
    base_run.add_argument("--sha", required=True)
    base_run.add_argument("--exclude-run")
    read = commands.add_parser("read")
    read.add_argument("pr", type=int)
    read.add_argument("--format", choices=("human", "json"), default="human")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    return {"report": command_report, "publish": command_publish, "base-run": command_base_run,
            "read": command_read, "selftest": lambda _: selftest()}[arguments.command](arguments)


if __name__ == "__main__":
    sys.exit(main())
