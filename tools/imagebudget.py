#!/usr/bin/env python3
"""imagebudget - the shipped images' flash and internal RAM, held to a baseline that only falls without a named reason.

    imagebudget.py measure BUILD_DIR...            the figures of each linked image, read from its panel.map
    imagebudget.py check --built FILE [--base REV --pull N]
                                                   hold the images CI built to benchmarks/image-budget.json
    imagebudget.py record --why "ID: reason" TARGET/FIGURE=BYTES...
                                                   write figures into the baseline (a raise, a saving, a new target)
    imagebudget.py lower --built FILE              write only the savings into the baseline, never a raise
    imagebudget.py selftest                        break each rule on a made-up image and expect a refusal

A figure past its baseline by more than its tolerance fails, so does one the baseline holds that the image no
longer has, and an image over its slot less 64 KiB; one under it only warns, with the `record` line, and the
scheduled run on main lowers it (`lower`), so a saving never fails a pull request. A baseline raised in a pull
request needs a `Budget:` line in its body naming TARGET/FIGURE and a register id. The figures are the linker's
own output sections less their alignment fill: flash_code .flash.text; flash_rodata .flash.rodata, .flash.appdesc, .flash.tdata;
dram_static .dram0.data, .dram0.bss, .noinit; iram_code .iram0.*; image_bytes is panel.bin, held to the slot only
(signing pads it to 64 KiB steps). @req CAP-7
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
from pathlib import Path

from ci_when import merged_onto

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "benchmarks" / "image-budget.json"
TARGETS = ROOT / "plugin" / "targets.json"
REGISTER = ROOT / "requirements.yml"
SETS = ROOT / "panel" / "sets"
SLOT_RESERVE_BYTES = 65536          # one signing step of the slot stays free
SECTIONS = {
    "flash_code": (".flash.text",),
    "flash_rodata": (".flash.rodata", ".flash.appdesc", ".flash.tdata"),
    "dram_static": (".dram0.data", ".dram0.bss", ".noinit"),
    "iram_code": (".iram0.text", ".iram0.vectors", ".iram0.data", ".iram0.bss"),
}
# read-only data: 1 KiB while a cold and a parked build of one tree differ by ~820 B (display-fleet#3105)
TOLERANCE = {"flash_code": 256, "flash_rodata": 1024, "dram_static": 32, "iram_code": 32}
OUTPUT_SECTION = re.compile(r"^(\.[A-Za-z0-9_.]+)\s+0x[0-9a-f]+\s+0x([0-9a-f]+)", re.M)
FILL = re.compile(r"^ \*fill\*\s+0x[0-9a-f]+\s+0x([0-9a-f]+)", re.M)
LOWERED_WHY = "CAP-7: lowered to what the image links, by the scheduled run"
REGISTER_ID = re.compile(r"\b[A-Z]{2,5}-\d+\b")


class Refused(Exception):
    pass


def map_figures(map_text):
    """The four ratcheted figures of one linked image: each output section less its alignment fill, which moves
    by hundreds of bytes with archive member order between a cold and an incremental build of the same tree."""
    heads = list(OUTPUT_SECTION.finditer(map_text))
    sizes = {}
    for index, head in enumerate(heads):
        end = heads[index + 1].start() if index + 1 < len(heads) else len(map_text)
        fill = sum(int(size, 16) for size in FILL.findall(map_text, head.end(), end))
        sizes[head.group(1)] = sizes.get(head.group(1), 0) + int(head.group(2), 16) - fill
    return {figure: sum(sizes.get(name, 0) for name in names) for figure, names in SECTIONS.items()}


def measure(build_directory):
    build_directory = Path(build_directory)
    map_file, image = build_directory / "panel.map", build_directory / "panel.bin"
    if not map_file.is_file() or not image.is_file():
        raise Refused(f"{build_directory} has no panel.map and panel.bin: the image was not linked there")
    figures = map_figures(map_file.read_text(errors="replace"))
    if not figures["flash_code"]:
        raise Refused(f"{map_file} names no .flash.text: not a linker map this tool can read")
    figures["image_bytes"] = image.stat().st_size
    return figures


def slot_bytes(target):
    return json.loads(TARGETS.read_text())["targets"][target]["app_slot_bytes"]


def load_baseline(text=None):
    data = json.loads(BASELINE.read_text() if text is None else text)
    return data["figures"]


def write_baseline(figures):
    """One figure per line, so two pull requests that move different figures merge without a conflict."""
    lines = [f' {json.dumps(key)}: {json.dumps(figures[key])}' for key in sorted(figures)]
    BASELINE.write_text('{\n "figures": {\n' + ",\n".join(" " + line for line in lines) + "\n }\n}\n")


def register_ids():
    return set(re.findall(r"^\s*- id: ([A-Z]+-\d+)$", REGISTER.read_text(), re.M))


def compare(target, measured, baseline):
    """(failures, warnings, rows) for one image against the baseline's figures for its target; a saving only warns."""
    failures, warnings, rows = [], [], []
    budget = slot_bytes(target) - SLOT_RESERVE_BYTES
    if measured["image_bytes"] > budget:
        failures.append(f"{target}/image_bytes {measured['image_bytes']} is over its budget {budget} "
                        f"(slot less {SLOT_RESERVE_BYTES}): shrink the image")
    rows.append((target, "image_bytes", budget, measured["image_bytes"], measured["image_bytes"] - budget))
    for figure in SECTIONS:
        key = f"{target}/{figure}"
        value = measured[figure]
        if key not in baseline:
            failures.append(f"{key} {value} has no baseline: record it")
            rows.append((target, figure, None, value, None))
            continue
        base = baseline[key][0]
        rows.append((target, figure, base, value, value - base))
        if value > base + TOLERANCE[figure]:
            failures.append(f"{key} grew {value - base:+} B to {value} (tolerance {TOLERANCE[figure]}): "
                            f"raise it with a reason, or take the growth out")
        elif value < base - TOLERANCE[figure]:
            warnings.append(f"{key} shrank {value - base:+} B to {value}: record the saving so it stays saved")
    for key in baseline:
        if key.startswith(target + "/") and key.split("/", 1)[1] not in SECTIONS:
            failures.append(f"{key} is in the baseline and no longer measured: remove it by record, with a reason")
    return failures, warnings, rows


def budget_lines(body):
    """The `Budget:` lines of a pull request body: each declares one raised figure."""
    return [line.strip() for line in (body or "").splitlines() if line.strip().lower().startswith("budget:")]


def raised_without_reason(baseline, base_baseline, body):
    """Figures this change raised: each needs a register id in its `why` and a `Budget:` body line naming it."""
    known, failures = register_ids(), []
    declared = budget_lines(body)
    for key, (value, why) in sorted(baseline.items()):
        before = base_baseline.get(key)
        if before is None or value <= before[0]:
            continue
        if not any(found in known for found in REGISTER_ID.findall(why)) or why == before[1]:
            failures.append(f"{key} raised {value - before[0]:+} B: its `why` must be new and name a register id")
        named = [line for line in declared if key in line and any(found in known for found in REGISTER_ID.findall(line))]
        if not named:
            failures.append(f"{key} raised {value - before[0]:+} B: the PR body needs a line "
                            f"`Budget: {key} {value - before[0]:+} B <ID> <what it buys>`")
    return failures


def summary(rows):
    out = ["| image | figure | baseline (image: budget) | measured | delta |", "|---|---|---:|---:|---:|"]
    for target, figure, base, value, delta in rows:
        if figure == "image_bytes":
            change = f"{-delta} free"
        else:
            change = "new" if delta is None else f"{delta:+}"
        out.append(f"| {target} | {figure} | {'' if base is None else base} | {value} | {change} |")
    return "\n".join(out)


def base_baseline_at(revision, path="benchmarks/image-budget.json"):
    """The figures of the baseline at path as revision holds it: {} where it has none, None without a revision."""
    if not revision:
        return None
    shown = subprocess.run(["git", "show", f"{revision}:{path}"], cwd=ROOT,
                           capture_output=True, text=True)
    if shown.returncode:
        fetched = subprocess.run(["git", "fetch", "-q", "--depth=1", "origin", revision], cwd=ROOT,
                                 capture_output=True, text=True)
        shown = subprocess.run(["git", "show", f"{revision}:{path}"], cwd=ROOT,
                               capture_output=True, text=True)
        if shown.returncode and fetched.returncode:
            raise Refused(f"cannot read the base's baseline at {revision}: {fetched.stderr.strip()}")
    return load_baseline(shown.stdout) if shown.returncode == 0 else {}


def pull_request_body(number):
    """The body as it reads now, not as the event that started the run carried it: an edit then a re-run counts."""
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN")
    repository = os.environ.get("GITHUB_REPOSITORY")
    if not token or not repository:
        raise Refused("--pull needs GH_TOKEN and GITHUB_REPOSITORY to read the pull request's body")
    request = urllib.request.Request(f"https://api.github.com/repos/{repository}/pulls/{int(number)}",
                                     headers={"Authorization": f"token {token}",
                                              "Accept": "application/vnd.github+json"})
    try:
        with urllib.request.urlopen(request, timeout=60) as response:
            return json.load(response).get("body") or ""
    except (urllib.error.URLError, OSError, ValueError) as error:
        raise Refused(f"could not read pull request {number}'s body: {error}") from error


def command_measure(arguments):
    for directory in arguments.build_directories:
        print(json.dumps({"build": directory, **measure(directory)}))
    return 0


def moved_figures(target, rows):
    """TARGET/FIGURE=BYTES for each figure the baseline lacks or that moved past its tolerance."""
    return [f"{target}/{figure}={value}" for (_, figure, _, value, delta) in rows
            if figure != "image_bytes" and (delta is None or abs(delta) > TOLERANCE[figure])]


def raises_unnamed(arguments, baseline, path="benchmarks/image-budget.json"):
    """The rule on raises, against the base's baseline; the body is read only when something was raised."""
    onto = merged_onto(arguments.base)
    if onto != arguments.base:
        print(f"::notice::raises are counted from {onto[:12]}, the main this merge commit was built on, not the event's "
              f"base {arguments.base[:12]}, which predates it")
    base = base_baseline_at(onto, path)
    if base is None:
        return []
    raised = [key for key, (value, _) in baseline.items() if key in base and value > base[key][0]]
    body = ""
    if raised and arguments.body:
        body = Path(arguments.body).read_text()
    elif raised and arguments.pull:
        body = pull_request_body(arguments.pull)
    return raised_without_reason(baseline, base, body)


def publish(table, failures, moved, heading, tool, step_table=None, warnings=()):
    """The table on stdout and, with its failures and warnings, in the step summary (step_table if given); the record line."""
    print(table)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as step_summary:
            step_summary.write(f"### {heading}\n\n" + (step_table or table) + "\n\n"
                               + "".join(f"- {failure}\n" for failure in failures)
                               + "".join(f"- warning: {warning}\n" for warning in warnings))
    for failure in failures:
        print(f"::error::{failure}")
    for warning in warnings:
        print(f"::warning::{warning}")
    if moved:
        print(f"record what moved, with the requirement it serves:\n  python3 tools/{tool} record "
              f"--why \"<ID>: <what it buys>\" {' '.join(moved)}")


def report(rows, failures, moved, warnings):
    publish(summary(rows), failures, moved, "Flash and internal RAM against the baseline (CAP-7)", "imagebudget.py",
            warnings=warnings)


def built_targets(path):
    """The targets CI built, one per line of path, each once; none is a refusal, not a pass."""
    built = list(dict.fromkeys(line.strip() for line in Path(path).read_text().splitlines() if line.strip()))
    if not built:
        raise Refused(f"{path} names no built image, so nothing was measured: that is not a pass")
    return built


def command_check(arguments):
    baseline = load_baseline()
    failures, warnings, rows, moved = [], [], [], []
    for target in built_targets(arguments.built):
        target_failures, target_warnings, target_rows = compare(target, measure(SETS / target / "ship" / "build"), baseline)
        failures += target_failures
        warnings += target_warnings
        rows += target_rows
        moved += moved_figures(target, target_rows)
    known_targets = json.loads(TARGETS.read_text())["targets"]
    failures += [f"{key} names a target plugin/targets.json no longer has: remove it by hand, with a reason"
                 for key in baseline if key.split("/", 1)[0] not in known_targets]
    failures += raises_unnamed(arguments, baseline)
    report(rows, failures, moved, warnings)
    return 1 if failures else 0


def lower_figures(target, rows, baseline):
    """The baseline with each figure that fell past its tolerance set to what the image links; nothing else moves."""
    return {**baseline, **{f"{target}/{figure}": [value, LOWERED_WHY] for _, figure, _, value, delta in rows
                           if figure != "image_bytes" and delta is not None and delta < -TOLERANCE[figure]}}


def command_lower(arguments):
    baseline = load_baseline()
    for target in built_targets(arguments.built):
        baseline = lower_figures(target, compare(target, measure(SETS / target / "ship" / "build"), baseline)[2], baseline)
    write_baseline(baseline)
    return 0


def command_record(arguments):
    known = register_ids()
    if not any(found in known for found in REGISTER_ID.findall(arguments.why)):
        raise Refused(f"--why must name a register id that requirements.yml holds: {arguments.why!r}")
    figures = load_baseline() if BASELINE.exists() else {}
    for assignment in arguments.figures:
        key, _, value = assignment.partition("=")
        target, _, figure = key.partition("/")
        if figure not in SECTIONS or target not in json.loads(TARGETS.read_text())["targets"]:
            raise Refused(f"{key}: not TARGET/FIGURE with FIGURE one of {', '.join(SECTIONS)}")
        before = figures.get(key, [None])[0]
        figures[key] = [int(value), arguments.why]
        if before is not None and int(value) > before:
            print(f"Budget: {key} {int(value) - before:+} B {arguments.why}")
    write_baseline(figures)
    return 0


def made_up_map(code=0x100000, rodata=0x80000, data=0x2000, bss=0x8000, fill=0x10):
    return (f".iram0.text     0x40380000     0x9000\n.dram0.data     0x3fc8a600     {data:#x}\n"
            f".dram0.bss      0x3fc8de00     {bss:#x}\n.flash.text     0x42000020   {code:#x}\n"
            f".flash.appdesc  0x3c1a0020      0x100\n.flash.rodata   0x3c1a0120   {rodata + fill:#x}\n"
            f" .rodata.table  0x3c1a0120      0x8 libpanel.a(table.c.obj)\n *fill*         0x3c1a0128   {fill:#x}\n")


def command_selftest(_arguments):
    target = "esp32c3-4mb"
    figures = {**map_figures(made_up_map()), "image_bytes": 1024}
    baseline = {f"{target}/{figure}": [figures[figure], "CAP-7: selftest"] for figure in SECTIONS}

    def failures_for(**changes):
        with tempfile.TemporaryDirectory() as directory:
            Path(directory, "panel.map").write_text(made_up_map(**changes))
            Path(directory, "panel.bin").write_bytes(b"\0" * 1024)
            return compare(target, measure(directory), baseline)

    cases = [
        ("unchanged passes", failures_for()[0], False),
        ("growth within tolerance passes", failures_for(code=0x100000 + 200)[0], False),
        ("the same content with other alignment fill passes", failures_for(fill=0x400)[0], False),
        ("1 KB of code fails", failures_for(code=0x100000 + 1024)[0], True),
        ("2 KB of read-only data fails", failures_for(rodata=0x80000 + 2048)[0], True),
        ("64 B of static DRAM fails", failures_for(bss=0x8000 + 64)[0], True),
        ("a saving does not fail", failures_for(code=0x100000 - 4096)[0], False),
        ("a saving warns", not failures_for(code=0x100000 - 4096)[1], False),
        ("growth within tolerance does not warn", failures_for(code=0x100000 + 200)[1], False),
        ("a saving of code next to growth of data still fails", failures_for(code=0x100000 - 4096, rodata=0x80000 + 2048)[0], True),
        ("a saving of data next to growth of code still fails", failures_for(rodata=0x80000 - 4096, code=0x100000 + 1024)[0], True),
    ]
    image = {"image_bytes": slot_bytes(target)}
    cases.append(("an image over its slot fails", compare(target, {**figures, **image}, baseline)[0], True))
    cases.append(("a baselined figure no longer measured fails",
                  compare(target, figures, {**baseline, f"{target}/gone": [1, "CAP-7"]})[0], True))
    mixed = {**figures, "flash_code": figures["flash_code"] - 4096, "flash_rodata": figures["flash_rodata"] + 2048}
    lowered = lower_figures(target, compare(target, mixed, baseline)[2], baseline)
    cases.append(("lowering leaves no saving to warn of", compare(target, mixed, lowered)[1], False))
    cases.append(("lowering never raises a figure", [key for key in lowered if lowered[key][0] > baseline[key][0]], False))
    cases.append(("lowering leaves growth failing", not compare(target, mixed, lowered)[0], False))
    raised = {**baseline, f"{target}/flash_code": [figures["flash_code"] + 4096, "CAP-7: a new screen"]}
    cases.append(("a raise without a body line fails", raised_without_reason(raised, baseline, ""), True))
    cases.append(("a raise with no new why fails",
                  raised_without_reason({**raised, f"{target}/flash_code": [raised[f"{target}/flash_code"][0], "CAP-7: selftest"]},
                                        baseline, f"Budget: {target}/flash_code +4096 B CAP-7"), True))
    cases.append(("a raise named in the body passes",
                  raised_without_reason(raised, baseline, f"Budget: {target}/flash_code +4096 B CAP-7 a new screen"), False))
    return selftest_result(cases)


def selftest_result(cases):
    """Each (name, failures, expected to fail) printed ok or BAD; 1 if any is BAD."""
    for name, failed, expected in cases:
        print(f"{'ok ' if bool(failed) == expected else 'BAD'} {name}")
    return 1 if any(bool(failed) != expected for _, failed, expected in cases) else 0


def budget_commands(parser, check, record, lower, selftest, figure):
    """The check, record, lower and selftest commands both baselines share; the subparsers, for a tool's own measure."""
    commands = parser.add_subparsers(dest="command", required=True)
    check_parser = commands.add_parser("check", help="hold the built images to the baseline")
    check_parser.add_argument("--built", required=True, help="file naming one built target per line (CI writes it)")
    check_parser.add_argument("--base", help="the pull request's base commit; raises against it need a reason")
    check_parser.add_argument("--pull", help="the pull request's number; its body is read from the API (GH_TOKEN)")
    check_parser.add_argument("--body", help="a file holding the pull request's body, instead of --pull")
    check_parser.set_defaults(run=check)
    record_parser = commands.add_parser("record", help="write figures into the baseline")
    record_parser.add_argument("--why", required=True, help='"<register id>: what the bytes buy"')
    record_parser.add_argument("figures", nargs="+", metavar=figure)
    record_parser.set_defaults(run=record)
    lower_parser = commands.add_parser("lower", help="write only the savings into the baseline, never a raise")
    lower_parser.add_argument("--built", required=True, help="file naming one built target per line (CI writes it)")
    lower_parser.set_defaults(run=lower)
    commands.add_parser("selftest", help="each rule, broken, is refused").set_defaults(run=selftest)
    return commands


def run_command(parser, argv, tool):
    arguments = parser.parse_args(argv)
    try:
        return arguments.run(arguments)
    except Refused as refusal:
        print(f"{tool}: {refusal}", file=sys.stderr)
        return 2


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = budget_commands(parser, command_check, command_record, command_lower, command_selftest, "TARGET/FIGURE=BYTES")
    measure_parser = commands.add_parser("measure", help="the figures of linked images")
    measure_parser.add_argument("build_directories", nargs="+")
    measure_parser.set_defaults(run=command_measure)
    return run_command(parser, argv, "imagebudget")


if __name__ == "__main__":
    sys.exit(main())
