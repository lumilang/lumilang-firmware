#!/usr/bin/env python3
"""record_from_ci - write the flash, RAM, LVGL, LumiLang and firmware baselines from what CI measured. @req CAP-9

    python3 tools/record_from_ci.py PR-OR-RUN [--why "ID: cause"]   record the failed baseline steps' figures
    python3 tools/record_from_ci.py selftest

CI is the authority: a lab build differs from CI by a few KB. The latest build run on the pull request head (or the
given run id) is read for each panel job whose step "Flash, internal RAM and LVGL held to their baselines" failed;
the printed `record` commands (imagebudget, lvglcensus, lumilangcensus, firmwarecensus; a census that prints none is derived from its
table) are applied with the tools' own `record`. Refused, with nothing written: a run not finished or cancelled, a head
that is not this tree's HEAD, a raise past a tool's tolerance (the `Budget:` line the PR body needs is printed).
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
STEP = "Flash, internal RAM and LVGL held to their baselines"
IMAGE_TOLERANCE = {"flash_code": 256, "flash_rodata": 1024, "dram_static": 32, "iram_code": 32}
CENSUS_TOLERANCE = 256
BASELINES = {"imagebudget": "image-budget.json", "lvglcensus": "lvgl-usage.json", "lumilangcensus": "lumilang-usage.json",
             "firmwarecensus": "firmware-usage.json"}
TOOLS = tuple(BASELINES)
ESCAPE_CODE = re.compile(r"\x1b\[[0-9;]*[a-zA-Z]")
STAMP = re.compile(r"^\d{4}-\d\d-\d\dT[\d:.]+Z ?")
RECORD = re.compile(r'python3 tools/(imagebudget|lvglcensus|lumilangcensus|firmwarecensus)\.py record --why "[^"]*" (\S+=\d+(?: \S+=\d+)*)\s*$')
ROW = re.compile(r"^\|\s*(.+?)\s*\|\s*(.+?)\s*\|\s*(.+?)\s*\|\s*(.+?)\s*\|\s*(.+?)\s*\|")
BATCH = 100
TABLES = (("| image | figure |", "imagebudget"), ("| image/module |", "lvglcensus"), ("| image/part |", "lumilangcensus"),
          ("| image/firmware part |", "firmwarecensus"))


class Refused(Exception):
    pass


def clean(text):
    return [STAMP.sub("", ESCAPE_CODE.sub("", line)) for line in text.splitlines()]


def record_commands(lines):
    """{tool: {key: value}} from the record commands a log prints."""
    found = {}
    for line in lines:
        match = RECORD.search(line.strip())
        if match:
            for assignment in match.group(2).split():
                key, _, value = assignment.partition("=")
                found.setdefault(match.group(1), {})[key] = int(value)
    return found


def table_section(head):
    for prefix, tool in TABLES:
        if head.startswith(prefix):
            return tool
    return None


def table_moved(section, cells):
    """(key, measured) of a table row that moved past its tolerance, else None."""
    if section == "imagebudget":
        image, figure, base, measured = cells[:4]
        if figure not in IMAGE_TOLERANCE or not base.isdigit() or not measured.isdigit():
            return None
        moved = abs(int(measured) - int(base)) > IMAGE_TOLERANCE[figure]
        return (f"{image}/{figure}", int(measured)) if moved else None
    key, base, measured = cells[:3]
    if "/" not in key or not measured.isdigit() or (base.isdigit() and abs(int(measured) - int(base)) <= CENSUS_TOLERANCE):
        return None
    return key, int(measured)


def parse_log(text):
    """{tool: {key: value}} of one job log: the printed record commands, else the figures its table says moved."""
    lines = clean(text)
    found = record_commands(lines)
    section = None
    for line in lines:
        head = line.strip()
        section = table_section(head) or (section if head.startswith("|") else None)
        match = ROW.match(head)
        if section is None or section in found or not match:
            continue
        moved = table_moved(section, match.groups())
        if moved:
            found.setdefault("~" + section, {})[moved[0]] = moved[1]
    for name in TOOLS:
        if "~" + name in found:
            found[name] = found.pop("~" + name)
    return found


def tolerance(tool, key):
    return IMAGE_TOLERANCE.get(key.rpartition("/")[2], 0) if tool == "imagebudget" else CENSUS_TOLERANCE


def load_figures(tool, root=ROOT):
    path = root / "benchmarks" / BASELINES[tool]
    return {key: entry[0] for key, entry in json.loads(path.read_text())["figures"].items()} if path.exists() else {}


def over_budget(tool, wanted, baseline):
    """The `Budget:` lines of the raises past the tool's tolerance; each is a decision for the PR author."""
    lines = []
    for key, value in sorted(wanted.items()):
        before = baseline.get(key)
        if before is not None and value > before + tolerance(tool, key):
            lines.append(f"Budget: {key} {value - before:+} B <ID> <what it buys>")
    return lines


def summarize(changes):
    """Per image: figures changed, bytes up, bytes down; and the totals."""
    images = {}
    for _tool, wanted, baseline in changes:
        for key, value in wanted.items():
            delta = value - baseline.get(key, 0) if value else -baseline.get(key, 0)
            if delta == 0:
                continue
            row = images.setdefault(key.split("/", 1)[0], [0, 0, 0])
            row[0] += 1
            row[1 if delta > 0 else 2] += abs(delta)
    lines = [f"{image}: {count} figure(s) changed, +{up} B / -{down} B" for image, (count, up, down) in sorted(images.items())]
    up, down = sum(row[1] for row in images.values()), sum(row[2] for row in images.values())
    lines.append(f"total: +{up} B up, -{down} B down, net {up - down:+} B")
    return lines


def check_run(run, head):
    """Raise Refused unless the run finished uncancelled on this tree's head."""
    if run.get("status") != "completed":
        raise Refused(f"run {run.get('databaseId')} is {run.get('status')}: wait for it to finish")
    if run.get("conclusion") == "cancelled":
        raise Refused(f"run {run.get('databaseId')} was cancelled: its figures are not complete; push or re-run")
    if run.get("headSha") != head:
        raise Refused(f"run {run.get('databaseId')} built {run.get('headSha', '')[:10]}, this tree is at {head[:10]}: "
                      f"check out the PR head")
    for job in run.get("jobs", []):
        for step in job.get("steps", []):
            if step.get("name") == STEP and step.get("status") != "completed":
                raise Refused(f"job {job.get('name')} has not finished its baseline step: wait")


def failed_jobs(run):
    return [job for job in run.get("jobs", [])
            if any(step.get("name") == STEP and step.get("conclusion") == "failure" for step in job.get("steps", []))]


def gh(*args):
    done = subprocess.run(["gh", *args], capture_output=True, text=True)
    if done.returncode:
        raise Refused(f"gh {' '.join(args[:3])} failed: {done.stderr.strip()[:300]}")
    return done.stdout


def find_run(target):
    fields = "databaseId,status,conclusion,headSha,jobs,createdAt"
    if int(target) < 10_000_000:
        sha = json.loads(gh("pr", "view", target, "--json", "headRefOid"))["headRefOid"]
        runs = json.loads(gh("run", "list", "--commit", sha, "--workflow", "build.yml", "--limit", "20",
                             "--json", "databaseId,createdAt"))
        if not runs:
            raise Refused(f"no build run on PR {target} head {sha[:10]}")
        target = str(max(runs, key=lambda run: run["createdAt"])["databaseId"])
    return json.loads(gh("run", "view", target, "--json", fields))


def job_log(job_id):
    return gh("api", "--allow-escape-sequences", f"repos/{repository()}/actions/jobs/{job_id}/logs")


def repository():
    return gh("repo", "view", "--json", "nameWithOwner", "--jq", ".nameWithOwner").strip()


def merge_jobs(logs):
    merged = {}
    for text in logs:
        for tool, figures in parse_log(text).items():
            merged.setdefault(tool, {}).update(figures)
    return merged


def main_record(arguments):
    done = subprocess.run(["git", "rev-parse", "HEAD"], cwd=ROOT, capture_output=True, text=True)
    if done.returncode:
        raise Refused(f"git rev-parse HEAD failed: {done.stderr.strip()}")
    head = done.stdout.strip()
    run = find_run(arguments.target)
    check_run(run, head)
    jobs = failed_jobs(run)
    if not jobs:
        print(f"run {run['databaseId']}: no baseline step failed, nothing to record")
        return 0
    wanted = merge_jobs(job_log(job["databaseId"]) for job in jobs)
    if not wanted:
        raise Refused(f"run {run['databaseId']}: the failed baseline steps print no figure to record")
    baselines = {tool: load_figures(tool) for tool in wanted}
    budgets = [line for tool in wanted for line in over_budget(tool, wanted[tool], baselines[tool])]
    if budgets:
        print("raised past the budget line, nothing recorded: each needs a PR body line with a register id and what it buys")
        print("\n".join(budgets))
        return 2
    for tool in TOOLS:
        figures = [f"{key}={value}" for key, value in sorted(wanted.get(tool, {}).items())]
        for start in range(0, len(figures), BATCH):
            done = subprocess.run([sys.executable, str(ROOT / "tools" / f"{tool}.py"), "record", "--why", arguments.why,
                                   *figures[start:start + BATCH]], cwd=ROOT, capture_output=True, text=True)
            if done.returncode:
                raise Refused(f"{tool} record refused: {(done.stderr or done.stdout).strip()[-300:]}")
    print("\n".join(summarize([(tool, wanted[tool], baselines[tool]) for tool in wanted])))
    return 0


def selftest(_arguments):
    text = (ROOT / "tools" / "fixtures" / "ci-baseline-log.txt").read_text()
    found = parse_log(text)
    expected = {"esp32c3-4mb/flash_code": 1683204, "esp32c3-4mb/flash_rodata": 645376,
                "esp32c3-4mb/dram_static": 110107, "esp32c3-4mb/iram_code": 42276}
    base = {"esp32c3-4mb/flash_code": 1685018, "esp32c3-4mb/flash_rodata": 646910,
            "esp32c3-4mb/dram_static": 110250, "esp32c3-4mb/iram_code": 42272}
    table = "\n".join(["| image | figure | baseline (image: budget) | measured | delta |", "|---|---|---:|---:|---:|",
                       "| a | image_bytes | 9 | 5 | 4 free |", "| a | flash_code | 1000 | 3000 | +2000 |",
                       "| a | flash_rodata | 1000 | 1500 | +500 |", "| a | dram_static | 100 | 120 | +20 |"])
    census = "| image/module | baseline | measured | delta | dead |\n|---|---:|---:|---:|---:|\n" \
             "| a/total | 5000 | 5100 | +100 |  |\n| a/style | 5000 | 5900 | +900 |  |\n| a/new | - | 700 | |  |\n"
    cases = [
        ("the fixture's record command is read", found == {"imagebudget": expected}),
        ("a table gives the moved figures when no command is printed",
         parse_log(table) == {"imagebudget": {"a/flash_code": 3000}}),
        ("a census table gives what passed its tolerance", parse_log(census) == {"lvglcensus": {"a/style": 5900, "a/new": 700}}),
        ("the firmware census table is its own tool's, not LumiLang's",
         parse_log(census.replace("image/module", "image/firmware part")) == {"firmwarecensus": {"a/style": 5900, "a/new": 700}}),
        ("a saving is no budget line", over_budget("imagebudget", expected, base) == []),
        ("a raise past the line prints the Budget line",
         over_budget("imagebudget", {"a/flash_code": 3000}, {"a/flash_code": 1000}) == ["Budget: a/flash_code +2000 B <ID> <what it buys>"]),
        ("a raise within tolerance passes", over_budget("lvglcensus", {"a/x": 1200}, {"a/x": 1000}) == []),
        ("the summary counts bytes up and down", summarize([("imagebudget", expected, base)])[-1] == "total: +4 B up, -3491 B down, net -3487 B"),
    ]
    run = {"databaseId": 1, "status": "completed", "conclusion": "failure", "headSha": "a" * 40, "jobs": []}
    for name, change in (("an unfinished run", {"status": "in_progress"}), ("a cancelled run", {"conclusion": "cancelled"}),
                         ("another head", {"headSha": "b" * 40})):
        try:
            check_run({**run, **change}, "a" * 40)
            cases.append((f"{name} is refused", False))
        except Refused:
            cases.append((f"{name} is refused", True))
    check_run(run, "a" * 40)
    bad = [name for name, ok in cases if not ok]
    for name in bad:
        print(f"selftest failed: {name}", file=sys.stderr)
    print(f"record_from_ci selftest: {len(cases) - len(bad)}/{len(cases)}")
    return 1 if bad else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("target", help="PR number, run id, or `selftest`")
    parser.add_argument("--why", default="unknown", help='"<register id or unknown>: cause" (default unknown)')
    arguments = parser.parse_args()
    try:
        return selftest(arguments) if arguments.target == "selftest" else main_record(arguments)
    except Refused as refusal:
        print(f"refused: {refusal}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
