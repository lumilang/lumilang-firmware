#!/usr/bin/env python3
"""imagebudget - the shipped images' flash and internal RAM, held to a baseline that every change to them records.

    imagebudget.py measure BUILD_DIR... [--format human|json]  each linked image's figures (tools/sizerecords.py);
                                                   an emulator build is refused
    imagebudget.py check --built FILE [--base REV --pull N]
                                                   hold the images CI built to benchmarks/image-budget.json
    imagebudget.py record --why "ID: cause" | unknown [--at SHA] TARGET/FIGURE=BYTES...
                                                   write figures into the baseline (a raise, a saving, a new target)
    imagebudget.py lower --built FILE              write only the savings into the baseline, never a raise
    imagebudget.py selftest                        break each rule on a made-up image and expect a refusal

A figure past its baseline by more than its noise fails, so does one the baseline holds that the image no
longer has, and an image over its slot less 64 KiB: the noise is what two builds of one tree differ by, none for
code and RAM, 1 KiB for read-only data (display-fleet#3105), so a change records every byte it adds, and main
carries no growth no change owns. One under it only warns, with the `record` line, and the scheduled run on main
lowers it (`lower`), so a saving never fails a pull request. `record` writes the entry's `why` as given plus the
change from the base's figure, the main commit it was measured at (`--at`, default this branch's merge base) and
the date; the cause is a register id and what the bytes buy, or `unknown`. A baseline raised in a pull request
needs a new `why` that carries that change, and past the figure's tolerance (the per-PR line, which stays) a
`Budget:` line in its body naming TARGET/FIGURE. The figures are the linker's
own output sections less their alignment fill: flash_code .flash.text; flash_rodata .flash.rodata, .flash.appdesc, .flash.tdata;
dram_static .dram0.data, .dram0.bss, .noinit; iram_code .iram0.*; image_bytes is panel.bin, held to the slot only
(signing pads it to 64 KiB steps). An image of a target without PSRAM also holds dram_free, its internal DRAM bank
(dram0_0_seg) less every output section in it, fill included, and on a chip that cuts IRAM from the same bank (all but
the classic ESP32) less the IRAM sections too, in place of .dram0.dummy, the DRAM span that aliases them: the room documents live in there, a little under esp_idf_size's free DRAM, which leaves
out the IRAM end padding, .noinit and the heap start marker. Its
fall is the cost: it fails, and its rise warns. @req CAP-7
"""
import argparse
import functools
import json
import os
import re
import subprocess
import sys
import tempfile
import time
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
# the per-PR line: a raise past it needs a `Budget:` line and the maintainer's go; a smaller one is only recorded
TOLERANCE = {"flash_code": 256, "flash_rodata": 1024, "dram_static": 32, "iram_code": 32, "dram_free": 32}
# what two builds of one tree differ by: read-only data moved 4-888 B between runners (display-fleet#3105), the rest not at all
FIGURE_NOISE = {"flash_code": 0, "flash_rodata": 1024, "dram_static": 0, "iram_code": 0, "dram_free": 0}
ROOM = "dram_free"   # the one figure whose fall is the cost
REGION = re.compile(r"^(\w+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)", re.M)
PLACED = re.compile(r"^(\.[A-Za-z0-9_.]+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)", re.M)
UNKNOWN = "unknown"
# the tail `record` gives every why: the change from the base, the main commit it was measured at, the date
RECORDED = re.compile(r"; ([+-]\d+) B \(was (?:\d+|new)\) at [0-9a-f]{7,40}, \d{4}-\d{2}-\d{2}$")
OUTPUT_SECTION = re.compile(r"^(\.[A-Za-z0-9_.]+)\s+0x[0-9a-f]+\s+0x([0-9a-f]+)", re.M)
FILL = re.compile(r"^ \*fill\*\s+0x[0-9a-f]+\s+0x([0-9a-f]+)", re.M)
LOWERED_WHY = "CAP-7: lowered to what the image links, by the scheduled run"
REGISTER_ID = re.compile(r"\b[A-Z]{2,5}-\d+\b")


class Refused(Exception):
    pass


def checks_result(checks):
    """Print each (name, ok) selftest check and return the exit code."""
    for name, ok in checks:
        print(("ok    " if ok else "FAIL  ") + name)
    return 0 if all(ok for _, ok in checks) else 1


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


def room_figure(map_text, target):
    """{ROOM: bytes} for an image of a target without PSRAM, else {}: its DRAM bank less what the link put in it."""
    spec = json.loads(TARGETS.read_text())["targets"].get(target, {})
    regions = {name: (int(origin, 16), int(length, 16)) for name, origin, length in REGION.findall(
        map_text.split("Linker script and memory map")[0])}
    if spec.get("psram_bytes", 1) or "dram0_0_seg" not in regions:
        return {}
    banks = [regions["dram0_0_seg"]] + ([regions["iram0_0_seg"]] if spec["chip"] != "esp32" and "iram0_0_seg" in regions else [])
    held = sum(int(size, 16) for name, address, size in PLACED.findall(map_text)
               if name != ".dram0.dummy" and any(origin <= int(address, 16) < origin + length for origin, length in banks))
    return {ROOM: regions["dram0_0_seg"][1] - held}


def cost(figure, value, base):
    """What a figure moved by against its base, as a cost: free room falling, anything else rising."""
    return base - value if figure == ROOM else value - base


EMULATOR_BOARD = "board_qemu.c.obj"   # panel/main/CMakeLists.txt links it under PANEL_SIM alone; a board image has the real one


def measure(build_directory):
    build_directory = Path(build_directory)
    map_file, image = build_directory / "panel.map", build_directory / "panel.bin"
    if not map_file.is_file() or not image.is_file():
        raise Refused(f"{build_directory} has no panel.map and panel.bin: the image was not linked there")
    text = map_file.read_text(errors="replace")
    if EMULATOR_BOARD in text:
        raise Refused(f"{build_directory} is an emulator build (PANEL_SIM=1), which no board runs: build it again with PANEL_SIM unset")
    figures = map_figures(text)
    if not figures["flash_code"]:
        raise Refused(f"{map_file} names no .flash.text: not a linker map this tool can read")
    figures["image_bytes"] = image.stat().st_size
    return figures


def measure_target(target):
    """measure() of the target's ship image, with its free DRAM when it has no PSRAM."""
    build_directory = SETS / target / "ship" / "build"
    return {**measure(build_directory), **room_figure((build_directory / "panel.map").read_text(errors="replace"), target)}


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
    """This register's ids and the pinned shared register's (lumilang-interfaces)."""
    shared = ROOT / "lumilang-interfaces" / "requirements.yml"
    return {found for path in (REGISTER, shared) if path.is_file()
            for found in re.findall(r"^\s*- id: ([A-Z]+-\d+)$", path.read_text(), re.M)}


def compare(target, measured, baseline):
    """(failures, warnings, rows) for one image against the baseline's figures for its target; a saving only warns."""
    failures, warnings, rows = [], [], []
    budget = slot_bytes(target) - SLOT_RESERVE_BYTES
    if measured["image_bytes"] > budget:
        failures.append(f"{target}/image_bytes {measured['image_bytes']} is over its budget {budget} "
                        f"(slot less {SLOT_RESERVE_BYTES}): shrink the image")
    rows.append((target, "image_bytes", budget, measured["image_bytes"], measured["image_bytes"] - budget))
    for figure in [name for name in measured if name != "image_bytes"]:
        key = f"{target}/{figure}"
        value = measured[figure]
        if key not in baseline:
            failures.append(f"{key} {value} has no baseline: record it")
            rows.append((target, figure, None, value, None))
            continue
        base = baseline[key][0]
        rows.append((target, figure, base, value, value - base))
        if cost(figure, value, base) > FIGURE_NOISE[figure]:
            failures.append(f"{key} {'fell' if figure == ROOM else 'grew'} {value - base:+} B to {value} and its baseline holds "
                            f"{base}: record it with its cause, or take the growth out")
        elif cost(figure, value, base) < -FIGURE_NOISE[figure]:
            warnings.append(f"{key} {'rose' if figure == ROOM else 'shrank'} {value - base:+} B to {value}: record the saving so it stays saved")
    for key in baseline:
        if key.startswith(target + "/") and key.split("/", 1)[1] not in measured:
            failures.append(f"{key} is in the baseline and no longer measured: remove it by record, with a reason")
    return failures, warnings, rows


def budget_lines(body):
    """The `Budget:` lines of a pull request body: each declares one raised figure."""
    return [line.strip() for line in (body or "").splitlines() if line.strip().lower().startswith("budget:")]


def is_unknown(why):
    """True for the cause `unknown` as `record` writes it: the word, then `; +N B ...`."""
    return why.split(";", 1)[0] == UNKNOWN


def names_reason(text, known):
    return any(found in known for found in REGISTER_ID.findall(text))


def reason_problem(raised, why, before_why, known):
    """What is wrong with the `why` of a raise, or None: it is new, names a register id or says `unknown`, and carries the raise."""
    if why == before_why or not (is_unknown(why) or names_reason(why, known)):
        return f"its `why` must be new and name a register id, or say `{UNKNOWN}`"
    recorded = RECORDED.search(why)
    if not recorded or int(recorded.group(1)) != raised:
        return "its `why` must carry that raise, the main commit it was measured at and the date: write it with `record`"
    return None


def raised_without_reason(baseline, base_baseline, body, limit):
    """Figures this change raised: each needs a `why` that `reason_problem` accepts, and past its limit (a function of the key) a `Budget:` body line naming it."""
    known, failures = register_ids(), []
    declared = budget_lines(body)
    for key, (value, why) in sorted(baseline.items()):
        before = base_baseline.get(key)
        if before is None or cost(key.rsplit("/", 1)[1], value, before[0]) <= 0:
            continue
        raised = cost(key.rsplit("/", 1)[1], value, before[0])
        problem = reason_problem(value - before[0], why, before[1], known)
        if problem:
            failures.append(f"{key} raised {raised:+} B: {problem}")
        if raised > limit(key) and not any(key in text and (names_reason(text, known) or re.search(rf"\b{UNKNOWN}\b", text))
                                                      for text in declared):
            failures.append(f"{key} raised {raised:+} B past its {limit(key)} B line: the PR body needs a line "
                            f"`Budget: {key} {raised:+} B <ID> <what it buys>`")
    return failures


@functools.cache
def measured_at(at=None, head_ok=False):
    """The main commit a figure was measured at: `at` as a commit, else this branch's merge base with origin/main, else (the
    scheduled run, which is on main) HEAD: a branch's own HEAD would read its already edited baseline as the base."""
    commands = [["rev-parse", "--verify", "--quiet", f"{at}^{{commit}}"]] if at else [["merge-base", "HEAD", "origin/main"]] + (
        [["rev-parse", "HEAD"]] if head_ok else [])
    for command in commands:
        found = subprocess.run(["git", *command], cwd=ROOT, capture_output=True, text=True)
        if found.returncode == 0 and found.stdout.strip():
            return found.stdout.strip()
    raise Refused(f"cannot name the main commit the figures were measured at ({at or 'not a git checkout'}): pass --at SHA")


def attributed(why, before, value, at):
    """why with the change it records, the main commit it was measured at and the date: `ID: cause; +24 B (was 5200) at 09e56b35, 2026-11-07`."""
    return (f"{why}; {value - (before or 0):+} B (was {'new' if before is None else before}) at {at[:8]}, "
            f"{time.strftime('%Y-%m-%d', time.gmtime())}")


def check_why(why):
    if why != UNKNOWN and not names_reason(why, register_ids()):
        raise Refused(f"--why must name a register id that requirements.yml holds, or be `{UNKNOWN}`: {why!r}")


def held_at(at, path):
    """The figures the baseline at `path` holds at the main commit `at`, which a record measures its change from; {} where it has none."""
    return base_baseline_at(at, Path(path).relative_to(ROOT).as_posix()) or {}


def record_assignments(arguments, path, figures, limit, shape):
    """The TARGET/NAME=BYTES words of a census `record` into figures; 0 removes a figure the image no longer links."""
    at = measured_at(arguments.at)
    held = held_at(at, path)
    for assignment in arguments.figures:
        key, _, value = assignment.partition("=")
        if "/" not in key or not value.isdigit():
            raise Refused(f"{assignment}: not {shape}=BYTES")
        if int(value) == 0:
            figures.pop(key, None)
        else:
            record_figure(figures, key, int(value), arguments.why, limit, held.get(key, [None])[0], at)


def record_figure(figures, key, value, why, limit, held, at):
    """figures[key] = [value, why with its change]; held is the figure at the base (None: new).
    A raise past its limit prints the `Budget:` line the PR body needs."""
    figures[key] = [value, attributed(why, held, value, at)]
    if held is not None and value - held > limit(key):
        print(f"Budget: {key} {value - held:+} B {why}")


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


def broker_note(build_directory):
    """What to say of an image a lab's login shell built its broker settings into, which no shipped image has; never a value of one."""
    commands = Path(build_directory) / "compile_commands.json"
    if not commands.is_file() or not re.search(r"-D(?:PANEL_MQTT|MQTT_LINK)_URI=", commands.read_text(errors="replace")):
        return ""
    return (f"imagebudget: {build_directory} has broker settings built in (PANEL_MQTT_*, MQTT_LINK_*), as a lab's login shell sets them: "
            "larger than the shipped image; compare it only with another such build")


def command_measure(arguments):
    import sizerecords
    for note in filter(None, map(broker_note, arguments.build_directories)):
        print(note, file=sys.stderr)
    records = [row for directory in arguments.build_directories
               for row in sizerecords.image_records(sizerecords.chip_of(directory), measure(directory))]
    print(sizerecords.render(records, arguments.format))
    return 0


def moved_figures(target, rows):
    """TARGET/FIGURE=BYTES for each figure the baseline lacks or that moved past its noise."""
    return [f"{target}/{figure}={value}" for (_, figure, _, value, delta) in rows
            if figure != "image_bytes" and (delta is None or abs(delta) > FIGURE_NOISE[figure])]


def body_of(arguments):
    """The pull request's body: the --body file, or the live body of --pull."""
    return Path(arguments.body).read_text() if arguments.body else pull_request_body(arguments.pull) if arguments.pull else ""


def warn_unknown(baseline, raised):
    """One warning for the raises whose cause is `unknown`: a change nobody owns is said, not passed."""
    unknown = [key for key in raised if is_unknown(baseline[key][1])]
    if unknown:
        print(f"::warning::{len(unknown)} figure(s) raised by an unknown cause, {sum(raised[key] for key in unknown):+} B: "
              f"{', '.join(unknown[:5])}{' ...' if len(unknown) > 5 else ''}")


def raises_unnamed(arguments, baseline, limit, path="benchmarks/image-budget.json"):
    """The rule on raises, against the base's baseline; the body is read only when something past `limit` was raised."""
    onto = merged_onto(arguments.base)
    if onto != arguments.base:
        print(f"::notice::raises are counted from {onto[:12]}, the main this merge commit was built on, not the event's "
              f"base {arguments.base[:12]}, which predates it")
    base = base_baseline_at(onto, path)
    if base is None:
        return []
    raised = {key: value - base[key][0] for key, (value, _) in baseline.items() if key in base and value > base[key][0]}
    warn_unknown(baseline, raised)
    past = any(by > limit(key) for key, by in raised.items())
    return raised_without_reason(baseline, base, body_of(arguments) if past else "", limit)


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
        print(f"record what moved, with its cause (a register id and what it buys, or unknown):\n  python3 tools/{tool} record "
              f"--why \"<ID>: <cause>\" {' '.join(moved)}")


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
        target_failures, target_warnings, target_rows = compare(target, measure_target(target), baseline)
        failures += target_failures
        warnings += target_warnings
        rows += target_rows
        moved += moved_figures(target, target_rows)
    known_targets = json.loads(TARGETS.read_text())["targets"]
    failures += [f"{key} names a target plugin/targets.json no longer has: remove it by hand, with a reason"
                 for key in baseline if key.split("/", 1)[0] not in known_targets]
    failures += raises_unnamed(arguments, baseline, line_of)
    report(rows, failures, moved, warnings)
    return 1 if failures else 0


def line_of(key):
    """The per-PR line of a TARGET/FIGURE key."""
    return TOLERANCE[key.rsplit("/", 1)[1]]


def lower_figures(target, rows, baseline):
    """The baseline with each figure that fell past its noise set to what the image links; nothing else moves."""
    at = measured_at(head_ok=True)
    return {**baseline, **{f"{target}/{figure}": [value, attributed(LOWERED_WHY, base, value, at)]
                           for _, figure, base, value, delta in rows
                           if figure != "image_bytes" and delta is not None and cost(figure, value, base) < -FIGURE_NOISE[figure]}}


def command_lower(arguments):
    baseline = load_baseline()
    for target in built_targets(arguments.built):
        baseline = lower_figures(target, compare(target, measure_target(target), baseline)[2], baseline)
    write_baseline(baseline)
    return 0


def command_record(arguments):
    check_why(arguments.why)
    at = measured_at(arguments.at)
    held = held_at(at, BASELINE)
    figures = load_baseline() if BASELINE.exists() else {}
    for assignment in arguments.figures:
        key, _, value = assignment.partition("=")
        target, _, figure = key.partition("/")
        if figure not in [*SECTIONS, ROOM] or target not in json.loads(TARGETS.read_text())["targets"] or not value.isdigit():
            raise Refused(f"{assignment}: not TARGET/FIGURE=BYTES with FIGURE one of {', '.join([*SECTIONS, ROOM])}")
        record_figure(figures, key, int(value), arguments.why, line_of, held.get(key, [None])[0], at)
    write_baseline(figures)
    return 0


def made_up_map(code=0x100000, rodata=0x80000, data=0x2000, bss=0x8000, fill=0x10, board=""):
    return (f".iram0.text     0x40380000     0x9000\n.dram0.data     0x3fc8a600     {data:#x}\n"
            f".dram0.bss      0x3fc8de00     {bss:#x}\n.flash.text     0x42000020   {code:#x}\n"
            f".flash.appdesc  0x3c1a0020      0x100\n.flash.rodata   0x3c1a0120   {rodata + fill:#x}\n"
            f" .rodata.table  0x3c1a0120      0x8 libpanel.a(table.c.obj)\n *fill*         0x3c1a0128   {fill:#x}\n{board}")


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
        ("1 B of code that is not recorded fails", failures_for(code=0x100000 + 1)[0], True),
        ("200 B of code that is not recorded fails", failures_for(code=0x100000 + 200)[0], True),
        ("1 B of static DRAM that is not recorded fails", failures_for(bss=0x8000 + 1)[0], True),
        ("read-only data inside its noise passes", failures_for(rodata=0x80000 + 1000)[0], False),
        ("the same content with other alignment fill passes", failures_for(fill=0x400)[0], False),
        ("1 KB of code fails", failures_for(code=0x100000 + 1024)[0], True),
        ("2 KB of read-only data fails", failures_for(rodata=0x80000 + 2048)[0], True),
        ("64 B of static DRAM fails", failures_for(bss=0x8000 + 64)[0], True),
        ("a saving does not fail", failures_for(code=0x100000 - 4096)[0], False),
        ("a saving warns", not failures_for(code=0x100000 - 4096)[1], False),
        ("a saving of 1 B warns", not failures_for(code=0x100000 - 1)[1], False),
        ("a saving of code next to growth of data still fails", failures_for(code=0x100000 - 4096, rodata=0x80000 + 2048)[0], True),
        ("a saving of data next to growth of code still fails", failures_for(rodata=0x80000 - 4096, code=0x100000 + 1024)[0], True),
    ]
    try:
        refused = not failures_for(board=f" .text          0x42000020      0x8 libmain.a({EMULATOR_BOARD})\n")
    except Refused as why:
        refused = "emulator build" in str(why)
    cases.append(("an emulator build is refused", refused, True))
    with tempfile.TemporaryDirectory() as directory:
        commands = Path(directory, "compile_commands.json")
        commands.write_text('[{"command": "cc -DMQTT_LINK_VERB_STACK=12288 -c a.c"}]')
        cases.append(("an image without a broker is not noted", broker_note(directory), False))
        commands.write_text('[{"command": "cc -DMQTT_LINK_URI=\\\"mqtt://made.up:1883\\\" -c a.c"}]')
        note = broker_note(directory)
        cases.append(("an image with a broker built in is noted, without its address", note and "made.up" not in note, True))
    image = {"image_bytes": slot_bytes(target)}
    cases.append(("an image over its slot fails", compare(target, {**figures, **image}, baseline)[0], True))
    cases.append(("a baselined figure no longer measured fails",
                  compare(target, figures, {**baseline, f"{target}/gone": [1, "CAP-7"]})[0], True))
    mixed = {**figures, "flash_code": figures["flash_code"] - 4096, "flash_rodata": figures["flash_rodata"] + 2048}
    lowered = lower_figures(target, compare(target, mixed, baseline)[2], baseline)
    cases.append(("lowering leaves no saving to warn of", compare(target, mixed, lowered)[1], False))
    cases.append(("lowering never raises a figure", [key for key in lowered if lowered[key][0] > baseline[key][0]], False))
    cases.append(("lowering leaves growth failing", not compare(target, mixed, lowered)[0], False))
    bank = "Memory Configuration\n\niram0_0_seg      0x40380000         0x0004e710         xr\n" \
           "dram0_0_seg      0x3fc80000         0x0004e710         rw\nLinker script and memory map\n"
    room = room_figure(bank + made_up_map(), target)
    cases.append(("free DRAM is the bank less IRAM and DRAM", room != {ROOM: 0x4e710 - 0x9000 - 0x2000 - 0x8000}, False))
    roomed = {**baseline, f"{target}/{ROOM}": [room.get(ROOM, 0), "CAP-7: selftest"]}
    fell = {**figures, ROOM: room.get(ROOM, 0) - 1}
    cases.append(("1 B less free DRAM that is not recorded fails", compare(target, fell, roomed)[0], True))
    cases.append(("more free DRAM warns", not compare(target, {**figures, ROOM: room.get(ROOM, 0) + 8}, roomed)[1], False))
    cases.append(("a target with PSRAM has no free DRAM figure", room_figure(bank + made_up_map(), "esp32s3"), False))
    return selftest_result(cases + record_cases(f"{target}/flash_code", figures["flash_code"], line_of))


def record_cases(key, held, limit):
    """The cases of the rules on a raise of one figure the baseline holds as `held`, the same in each census and the budget."""
    base = {key: [held, "CAP-7: selftest"]}
    line = limit(key)

    def raised(by, why="CAP-7: a new screen"):
        return {key: [held + by, attributed(why, held, held + by, "0123456789abcdef")]}

    body = f"Budget: {key} {line + 1:+} B CAP-7 a new screen"
    return [
        ("a raise under its line that records its change needs no body line", raised_without_reason(raised(1), base, "", limit), False),
        ("a raise past its line without a body line fails", raised_without_reason(raised(line + 1), base, "", limit), True),
        ("a raise past its line named in the body passes", raised_without_reason(raised(line + 1), base, body, limit), False),
        ("a raise with no new why fails", raised_without_reason({key: [held + 1, base[key][1]]}, base, "", limit), True),
        ("a raise whose why does not carry its change fails",
         raised_without_reason({key: [held + 1, "CAP-7: a new screen"]}, base, "", limit), True),
        ("a raise whose why carries another change fails",
         raised_without_reason({key: [held + 2, raised(1)[key][1]]}, base, "", limit), True),
        ("a raise of unknown cause that records its change passes", raised_without_reason(raised(1, UNKNOWN), base, "", limit), False),
        ("a raise whose why names no register id and is not unknown fails", raised_without_reason(raised(1, "a new screen"), base, "", limit), True),
        ("a raise whose why only mentions the word unknown fails", raised_without_reason(raised(1, "a crash, cause unknown"), base, "", limit), True),
        ("a saving needs no reason", raised_without_reason({key: [held - 1, "CAP-7: selftest"]}, base, "", limit), False),
    ]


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
    record_parser.add_argument("--why", required=True, help='"<register id>: the cause, what the bytes buy", or unknown')
    record_parser.add_argument("--at", help="the main commit the figures were measured at (default: this branch's merge base with origin/main)")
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
    measure_parser.add_argument("--format", choices=("human", "json"), default="human")
    measure_parser.set_defaults(run=command_measure)
    return run_command(parser, argv, "imagebudget")


if __name__ == "__main__":
    sys.exit(main())
