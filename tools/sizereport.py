#!/usr/bin/env python3
"""sizereport - one size report comment per pull request, current for its head: what the change moves against main. @req CAP-9 @req CI-52 @req CI-53

    sizereport.py report --figures DIR [--main FILE] [--cap FILE] --head SHA --base SHA [--pr N --comment] [--format human|json] [--absent SETS]
                         [--carried DIR --carried-from SHA]
                                                        what moved against main's figures; --comment writes the PR's one comment; --carried
                                                        fills the chips this head skipped from an earlier head's figures (CI-9 Layer B)
    sizereport.py publish --figures DIR [--previous FILE] [--classified-from SHA] [--cap FILE] --sha SHA --out FILE
                                                        main: the figures every pull request compares with (artifact size-figures); exit 1
                                                        when a chip measured in this push is over its cap plus its recorded exceptions; a leg
                                                        CI-9 skipped is published at SHA when --previous is the figures of --classified-from
                                                        and its figure was current there
    sizereport.py base-run --sha SHA [--exclude-run ID] this run's main base, and the main run whose figures it compares with (waits for a base main is still building)
    sizereport.py check-cap [--cap FILE]                benchmarks/flash-cap.json's own arithmetic: every chip's cap is its frozen code plus 0.5 %
                                                        room less the lowerings its ratchets ledger records, and carries its data; a file that cannot
                                                        be read fails too, because then the check did not run
    sizereport.py read PR [--format human|json]         the PR's report as the comment holds it, and whether it is current
    sizereport.py wait-artifact --run ID --name NAME --job JOB
                                                        waits while run ID has no artifact NAME and its job JOB has not ended: the
                                                        report reads the android job's figures without waiting for that job's tests
    sizereport.py selftest

A pull request into a branch other than main is compared with that branch by `tools/prgate.py` (against_base), from two of
these reports: its own, and the one CI wrote with the base commit as its head, read from a comment or a job log (report_in_log).

The comment starts `<!-- size-report head=<PR head> base=<main sha> -->`, then a fenced JSON block
{"schema": 1, "head", "base", "figures_at", "base_branch", "measured", "not_measured", "cap", "changes", "problems"}, all inside one collapsed <details> after a short visible table of what moved. Only what
moved is listed: a chip in `measured` with no entry in `changes` did not change; a chip CI did not measure is in
`not_measured` with the reason. `base` is the main commit CI merged the head onto; `figures_at` the main commit whose
published figures it was compared with (a pull request waits up to WAIT_SECONDS for main's run of `base` to publish; they differ
when it had not by then: rerun the `size report` job once it has). `cap` lists per measured chip main's `lumilang_code` plus `lvgl_code` total (the
executable sections of LumiLang and of LVGL: all data is left out, and shown on a line of its own so its growth stays visible), the head's and the
cap of benchmarks/flash-cap.json (CI-53); its `exceptions` are {"pr", "chips", "bytes", "reason"}, `bytes` the allowance on each chip listed, added by a
person after a critical fix. The rule on those sums: a raise on any chip needs the `flash-go` label, a `Cause:` line in the PR body and room under the
cap on every chip; `critical-fix` with a `Critical:` line replaces all three. A chip saving more than 256 B lowers its cap by 40 % of the saving in the same pull request (DEC-417): `cap_base` and `cap_head` are the caps at the merge base and in the merged tree, `cap_other` another edit of the file. A `cap` row also holds the head's `flash` total, for against_base. Per-part entries never fail. Until the per-file baselines go
(QUALITY-GATES.md), a broken rule is reported, not failed (prgate fails it). The schema lives in tools/sizerecords.py.
`android` holds the Android app's native libraries per ABI against main's (tools/android_sizes.py, CAP-7): shown, gated by nothing.
`minimal` holds LumiLang-minimal's three figures per chip against main's (tools/lumilangmin.py, MEA-22): shown, gated by nothing.
"""
import argparse
import contextlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sizerecords  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
SCHEMA = 1
CI_LOGIN = "github-actions"   # CI's account: no other account's comment is a size report
MARKER = "<!-- size-report head={head} base={base} -->"
MARKER_LINE = re.compile(r"^<!-- size-report head=([0-9a-f]{40}) base=(\S+) -->")
JSON_BLOCK = re.compile(r"^```json\n(.*?)\n```$", re.M | re.S)
ARTIFACT = "size-figures"
FLASH_GO_BYTES = 256       # the owner's line for firmware flash (flash less LumiLang and LVGL); prgate's `measured flash` row reads it from here
GATED = ("lumilang_code", "lvgl_code")   # what the cap holds: the executable sections of LumiLang and of LVGL (tools/lvglcensus.py is_code)
DATA = ("lumilang", "lvgl")   # their flash totals: less the code, the data the cap leaves out
GO_LABEL = "flash-go"
CRITICAL_LABEL = "critical-fix"   # the coordinator's label: allowed over the cap, each one listed for the owner
CAP_PATH = "benchmarks/flash-cap.json"
RATCHET_PERCENT, RATCHET_FLOOR = 40, 256   # a chip's saving above 256 B takes 40 % of itself off that chip's cap in the same pull request
RATCHETS = "ratchets"   # the cap file's ledger of those lowerings, one entry a pull request: a second for the same one is refused
CAP_FILE = ROOT / CAP_PATH
COMMENT_LIMIT = 60000      # GitHub refuses a comment past 65536 characters
SKIPPED = "CI-9: the diff reaches nothing this image reads, so its leg did not build it"
NO_FIGURES = "its leg left no figures file: the job was cancelled or timed out, or its upload failed"
LEG_REASONS = ("not built:", "the measure failed:")   # a leg's own reason for a set it has no figures of (tools/sizefigures.py collect)
NO_MAIN_FIGURE = "main has no published figures for this image"
NO_MAIN_CODE = "main's published figures for this image carry no code totals yet: main publishes them from its first run after the code ceiling lands, then rerun the `size report` job"
NO_CAP = f"{CAP_PATH} holds no cap for this image"
OBJECTS = "lumilang_objects_code"   # a metric main published until #5443 retired the LumiLang objects job: never compared
SHADER = "shader"   # sizerecords' metric of the paint shader per kind (tools/shader_census.py)
OLD_MAIN_FIGURE = "main's figure for this image is from {sha}: its leg left none at the published commit, so a change is not read against it"
MAIN_EVENTS = ("push", "schedule", "workflow_dispatch")
WAIT_SECONDS, WAIT_STEP = 240, 15   # a pull request waits this long for main's run of its base to publish; main's run takes about 8 minutes
ARTIFACT_WAIT_SECONDS = 1320   # the android job's queue and its 15-minute timeout; 6 minutes under the wait step's own, for the calls


def load_figures(directory, absent=""):
    """(measured chips, skipped chips, records) of every leg's file under directory; `absent` names the sets of legs the
    pull request's matrix left out (ci_changes.py legs), skipped as a leg's own file would say."""
    measured, skipped, records = [], absent.split(), []
    for path in sorted(Path(directory).glob("*.json")) if directory and Path(directory).is_dir() else []:
        data = json.loads(path.read_text())
        measured += data.get("measured", [])
        skipped += data.get("skipped", "").split()
        records += data.get("records", [])
    return measured, [chip for chip in skipped if chip not in measured], records


def leg_reasons(directory):
    """{chip: why} of the sets a leg's file names without figures (tools/sizefigures.py collect's `unmeasured`)."""
    reasons = {}
    for path in sorted(Path(directory).glob("*.json")) if directory and Path(directory).is_dir() else []:
        reasons.update(json.loads(path.read_text()).get("unmeasured", {}))
    return reasons


def with_leg_reasons(report, reasons):
    """The report with each chip it found no figures for carrying its leg's own reason, when the leg gave one."""
    report["not_measured"].update({chip: why for chip, why in reasons.items() if report["not_measured"].get(chip) == NO_FIGURES})
    return report


def carry(figures, carried, sha):
    """(figures, notes): each chip `figures` skipped that `carried` (load_figures of the run Layer B reused the panel job from, tools/ci_changes.py
    size_from) measured takes that run's records, current at `sha` because this head changes nothing its image reads; a note names it."""
    measured, skipped, records = figures
    sha = sha or ""
    taken = [chip for chip in carried[0] if chip in skipped]
    notes = [f"{', '.join(taken)}: figures carried from {sha[:12]}, an earlier head of this pull request whose panel job passed: this head changes "
             f"nothing its images read (CI-9 Layer B)"] if taken else []
    lost = skipped if sha and not carried[0] else []   # nothing arrived (an expired artifact): no chip may read as skipped by the diff
    notes += [f"{', '.join(lost)}: the figures of {sha[:12]} could not be carried, so these chips have no figure for this head"] if lost else []
    return (measured + taken, [chip for chip in skipped if chip not in taken and chip not in lost],
            records + [row for row in carried[2] if row["chip"] in taken]), notes


def read_cap(path=CAP_FILE):
    """({chip: cap}, {chip: cap plus the bytes of the exceptions recorded for it}): what a pull request and main are held to."""
    data = json.loads(Path(path).read_text())
    caps = {chip: row["cap"] for chip, row in data["chips"].items()}
    allowed = dict(caps)
    for exception in data["exceptions"]:
        for chip in exception["chips"]:
            allowed[chip] += exception["bytes"]
    return caps, allowed


def cap_problems(data):
    """A line per image of a flash cap file whose own figures do not hold together: its cap must be floor((lumilang_code + lvgl_code) x 1.005) less
    every lowering the ratchets ledger records for it, it must carry the data the cap leaves out, and an exception must name an image the file caps.
    This judges the repository's data, never the tool, so `check-cap` reports it and the selftest does not."""
    chips = data.get("chips")
    if not isinstance(chips, dict) or not chips:
        return ["the file holds no `chips`, so not one cap could be read from it"]
    problems = []
    for chip, row in chips.items():
        missing = [key for key in ("lumilang_code", "lvgl_code", "data", "cap") if not isinstance(row.get(key), int)]
        if missing:
            problems.append(f"{chip}: its row holds no whole-byte {', '.join(missing)}")
            continue
        frozen = row["lumilang_code"] + row["lvgl_code"]
        lowered = sum(entry.get("lowered", {}).get(chip, 0) for entry in data.get(RATCHETS, []))
        derived = frozen * 1005 // 1000 - lowered   # the 0.5 % room every cap was frozen with (owner 2026-11-20)
        if row["cap"] != derived:
            problems.append(f"{chip}: its cap reads {row['cap']:,} B, but its frozen code {frozen:,} B plus 0.5 % room less the {lowered:,} B its "
                            f"`{RATCHETS}` ledger lowers it by is {derived:,} B: a cap edit records itself in that ledger, in the same change")
        if row["data"] <= 0:
            problems.append(f"{chip}: no `data` figure beside its cap, so the flash the cap leaves out would go unreported")
    for exception in data.get("exceptions", []):
        if not isinstance(exception.get("bytes"), int):
            problems.append(f"the exception of #{exception.get('pr')} allows no whole-byte `bytes`, which read_cap adds to each cap it names")
        for chip in exception.get("chips", []):
            if chip not in chips:
                problems.append(f"the exception of #{exception.get('pr')} names {chip}, which the file caps no image for")
    return problems


def totals_of(records, metrics):
    """{chip: {metric: total}} of the totals among the records of those metrics."""
    totals = {}
    for row in records:
        if row["metric"] in metrics and "part" not in row:
            totals.setdefault(row["chip"], {})[row["metric"]] = row["head"]
    return totals


def chip_sums(records):
    """{chip: its lumilang_code total plus its lvgl_code total} of the records that hold both: the code the cap holds."""
    return {chip: sum(found.values()) for chip, found in totals_of(records, GATED).items() if set(found) == set(GATED)}


def data_figures(records):
    """{chip: (LumiLang data, LVGL data)}: each census's flash total less its code, which the cap does not hold."""
    return {chip: (found["lumilang"] - found["lumilang_code"], found["lvgl"] - found["lvgl_code"])
            for chip, found in totals_of(records, DATA + GATED).items() if len(found) == len(DATA + GATED)}


# --- comparing -----------------------------------------------------------------------------------------------------

def figure_entries(directory, key):
    """The entries under `key` of every figures file in directory: levels beside the chips' records, which no gate reads."""
    paths = sorted(Path(directory).glob("*.json")) if directory and Path(directory).is_dir() else []
    return [entry for path in paths for entry in json.loads(path.read_text()).get(key, [])]


def load_full_colour(directory):
    """The 24-bit and 32-bit images every leg measured (tools/sizefigures.py full-colour). @req CAP-11"""
    return figure_entries(directory, "full_colour")


def full_colour_notes(entries):
    """One line per full-colour image: its flash and LVGL bytes. Not set against the shipped image: that one carries other apps."""
    return [f"{entry['chip']} linked at {entry['depth']} bits (launcher, lumilang-remote, mqtt-link only): flash {entry['flash']:,} B, "
            f"LVGL {entry['lvgl']:,} B; a level, charged to no flash gate, and not comparable with the shipped image's apps" for entry in entries]


def load_android(directory):
    """The Android app's records the android job left (tools/android_sizes.py): none when it did not run. @req CAP-7"""
    return figure_entries(directory, "android")


def android_view(records, main):
    """{"at": main's commit of them, "changes": what moved, "libraries": how many, "apk": its bytes}: the libraries against main's published
    figures, a level when main has none. The APK is a level alone: main's is signed with the release key and carries its broker and update assets."""
    published = (main or {}).get("android") or {}
    libraries = [row for row in records if row["metric"] != "apk_file"]
    apk = next((row["head"] for row in records if row["metric"] == "apk_file"), None)
    found = {"at": published.get("sha"), "libraries": len({(row["chip"], row["part"]) for row in libraries}), "apk": apk}
    if not published:
        return {**found, "changes": libraries}
    base = [row for row in published["records"] if row["metric"] != "apk_file"]
    built = {row["chip"] for row in libraries}
    moved = changes(libraries, base, built)
    # A pull request that leaves Android's own C alone builds arm64-v8a only (.github/android-both-abis.txt): no drop to 0.
    unbuilt = sorted({row["chip"] for row in base} - built)
    return {**found, "changes": moved, "warnings": android_warnings(moved), "unbuilt": unbuilt}


def android_warnings(moved):
    """One line per library and ABI whose .text plus .rodata grew past FLASH_GO_BYTES against main: a warning, never a failure."""
    growth = {}
    for row in moved:
        if row["metric"] in ("library_text", "library_rodata"):
            growth[(row["chip"], row["part"])] = growth.get((row["chip"], row["part"]), 0) + row["delta"]
    return [f"{chip} {library}: .text + .rodata grew {delta:+,} B, over the {FLASH_GO_BYTES} B line (a warning, no gate)"
            for (chip, library), delta in sorted(growth.items()) if delta > FLASH_GO_BYTES]


def android_lines(view):
    """The comment's Android section: what moved against main, or its levels when main published none; nothing when the run built none."""
    if not view:
        return []
    title = f"**Android native libraries** ({view['libraries']} libraries, report-only, no gate; APK {view['apk']:,} B, a level)"
    if view["at"] is None:
        return ["", title + ": main has published none yet, so these are levels:", "", sizerecords.render(view["changes"])]
    unbuilt = [f"{chip.removeprefix('android-')}: not built on this pull request." for chip in view.get("unbuilt", [])]
    if not view["changes"]:
        return ["", title + f": nothing moved against main `{view['at'][:8]}`."] + unbuilt
    return (["", title + f" against main `{view['at'][:8]}`:", ""] + [f"- **{warning}**" for warning in view.get("warnings", [])]
            + ["", sizerecords.render(view["changes"])] + ([""] + unbuilt if unbuilt else []))


def load_minimal(directory, carried=None):
    """LumiLang-minimal's records the panel legs left (tools/lumilangmin.py measure), else those of the run whose figures this head carries
    (--carried): none when no leg measured it. @req MEA-22"""
    return figure_entries(directory, "minimal") or figure_entries(carried, "minimal")


def minimal_view(records, main):
    """{"at": main's commit of them, "rows": each total with main's as its base, "parts": the parts that moved}: main's figure of a
    chip or a metric this run did not measure (a pull request's link-only leg) is not shown, and a chip main has no figure for is a level."""
    published = (main or {}).get("minimal") or {}
    chips = {row["chip"] for row in records}
    measured = {(row["chip"], row["metric"]) for row in records}
    against = [row for row in published.get("records", []) if (row["chip"], row["metric"]) in measured]
    base = {key_of(row): row["head"] for row in against}
    rows = [sizerecords.record(row["chip"], row["metric"], row["head"], base=base.get(key_of(row)))
            for row in records if "part" not in row]
    parts = [row for row in changes(records, against, chips) if "part" in row] if published else []
    return {"at": published.get("sha"), "rows": sizerecords.order(rows), "parts": parts}


def minimal_published(records, previous, sha):
    """{"minimal": the entry main publishes}: this push's records at its commit, with main's last figures of a chip it did not measure;
    the previous entry, with its own commit, when no leg measured any; nothing when there never were any."""
    if not records:
        return {"minimal": previous} if previous else {}
    kept = [row for row in (previous or {}).get("records", []) if row["chip"] not in {new["chip"] for new in records}]
    return {"minimal": {"sha": sha, "records": sizerecords.order(records + kept)}}


def minimal_lines(view):
    """The comment's LumiLang-minimal section: every total, main -> head, and the parts that moved; nothing when no leg measured it."""
    if not view:
        return []
    against = f" against main `{view['at'][:8]}`" if view["at"] else "; main has published none yet, so these are levels"
    lines = ["", "**LumiLang-minimal** (the engine and its LVGL alone, lumilang/minimal; report-only, no gate)" + against + ":", "",
             sizerecords.render(view["rows"])]
    return lines + (["", sizerecords.render(view["parts"])] if view["parts"] else [])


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


def ratchet_bytes(change):
    """What a change of LumiLang + LVGL code on one chip takes off that chip's cap: 40 % of a saving above 256 B, rounded down, else nothing."""
    saving = -change
    return saving * RATCHET_PERCENT // 100 if saving > RATCHET_FLOOR else 0


def cap_rest(data):
    """A cap file less its caps and its ratchet ledger: what a lowering by the saving rule leaves as it was."""
    return {**{key: value for key, value in data.items() if key not in ("chips", RATCHETS)},
            "chips": {chip: {key: value for key, value in row.items() if key != "cap"} for chip, row in data.get("chips", {}).items()}}


def cap_edit(base, head):
    """{"cap_base", "cap_head", "cap_other"}: the caps of the cap file at the merge base and in the merged tree, and whether anything but the caps
    changed, or the ledger lost or rewrote an entry (appending is the rule's own edit)."""
    ledger_base, ledger_head = base.get(RATCHETS, []), head.get(RATCHETS, [])
    return {"cap_base": {chip: row["cap"] for chip, row in base["chips"].items()}, "cap_head": {chip: row["cap"] for chip, row in head["chips"].items()},
            "cap_other": cap_rest(base) != cap_rest(head) or ledger_head[:len(ledger_base)] != ledger_base}


def ratchet_check(report):
    """(problems, exact) of the saving rule over a report: a chip whose saving needs its cap lowered by more than the PR lowered it is a problem
    naming the bytes; `exact` when the caps moved, every one by exactly what the rule asks, and nothing else in the file did. A report with no
    caps at its base (written before the rule, or the read failed) cannot say: a problem when a chip needs a lowering."""
    rows, base, head = cap_rows(report), report.get("cap_base"), report.get("cap_head")
    needed = {row["chip"]: (ratchet_bytes(row["change"]), row["change"]) for row in rows}
    if base is None or head is None:
        return [f"{chip}: a saving of {-change:,} B takes {need:,} B off the cap, and this report has no caps at its base to compare: "
                "rerun the `size report` job" for chip, (need, change) in needed.items() if need], False
    lowered = {chip: base[chip] - head.get(chip, base[chip]) for chip in base} | {chip: None for chip in set(head) - set(base)}
    problems = [f"{chip}: LumiLang + LVGL code {change:+,} B takes {need:,} B off its cap ({RATCHET_PERCENT} % of a saving above {RATCHET_FLOOR} B); "
                f"it is lowered by {lowered.get(chip) or 0:,} B, {need - (lowered.get(chip) or 0):,} B short"
                for chip, (need, change) in needed.items() if (lowered.get(chip) or 0) < need]
    return problems, ratchet_exact(lowered, {chip: need for chip, (need, _) in needed.items()}, report.get("cap_other"))


def ratchet_exact(lowered, needed, other):
    """Whether a cap edit is the saving rule's alone: some cap moved, each by what `needed` asks of its chip, and no other edit."""
    moved = {chip: by for chip, by in lowered.items() if by != 0}
    return bool(moved) and not other and all(needed.get(chip, 0) == by for chip, by in moved.items()) and all(
        lowered.get(chip) == by for chip, by in needed.items())


def main_figures(main, measured):
    """(the measured chips main has a figure for at its published commit, {chip: why not}): an older figure is no reference."""
    at = (main or {}).get("at", {})
    unread = {chip: NO_MAIN_FIGURE if chip not in at else OLD_MAIN_FIGURE.format(sha=at[chip][:12])
              for chip in measured if at.get(chip) != (main or {}).get("sha")}
    return [chip for chip in measured if chip not in unread], unread


def cap_figures(chips, records, main_records, caps):
    """([{chip, main, head, cap, ...} of each chip with all the figures: the data is the flash the cap leaves out, main's and the head's LumiLang and LVGL
    parts of it], {chip: why} of the others)."""
    heads, mains = chip_sums(records), chip_sums(main_records)
    data, data_main = data_figures(records), data_figures(main_records)
    flashes = totals_of(records, ("flash",))
    predates = totals_of(main_records, DATA)
    found, missing = [], {}
    for chip in chips:
        if chip not in caps:
            missing[chip] = NO_CAP
        elif chip not in mains:
            missing[chip] = NO_MAIN_CODE if chip in predates else NO_MAIN_FIGURE
        elif chip not in heads:
            missing[chip] = NO_FIGURES
        else:
            found.append({"chip": chip, "main": mains[chip], "head": heads[chip], "cap": caps[chip], "data_main": sum(data_main.get(chip, (0, 0))),
                          "lumilang_data": data.get(chip, (0, 0))[0], "lvgl_data": data.get(chip, (0, 0))[1],
                          "flash": flashes.get(chip, {}).get("flash")})
    return found, missing


def compared_views(records, main_records):
    """(the head's records, main's records) to compare: the shader kinds only of a chip both measured, so a side that left none reads as unmeasured,
    not as a fall to 0 or a rise from it; never the LumiLang objects main published before #5443."""
    head = [row for row in records if row["metric"] != OBJECTS]
    shaded = {row["chip"] for row in head if row["metric"] == SHADER} & {row["chip"] for row in main_records if row["metric"] == SHADER}
    head = [row for row in head if row["metric"] != SHADER or row["chip"] in shaded]
    main = [row for row in main_records if (row["chip"] in shaded if row["metric"] == SHADER else row["metric"] != OBJECTS)]
    return head, main


def build_report(figures, main, head, base, expected=sizerecords.CHIPS, caps=None):
    """The report: what moved, chip by chip, against main's published figures (None: none could be found), and each chip's sums against its cap."""
    measured, skipped, records = figures
    main_records = (main or {}).get("records", [])
    compared, unread = main_figures(main, measured)
    cap, unjudged = cap_figures(sorted(compared, key=_chip_order), records, main_records, read_cap()[0] if caps is None else caps)
    judged = [row["chip"] for row in cap]
    not_measured = {**dict.fromkeys(skipped, SKIPPED), **{chip: NO_FIGURES for chip in expected if chip not in measured and chip not in skipped},
                    **unread, **unjudged}
    head_view, main_view = compared_views(records, main_records)
    return {"schema": SCHEMA, "head": head, "base": base, "figures_at": (main or {}).get("sha"),
            "measured": judged, "not_measured": {chip: why for chip, why in sorted(not_measured.items()) if chip not in judged}, "cap": cap,
            "changes": changes(head_view, main_view, set(judged)), "notes": [], "problems": []}


def head_total(report, row, metric):
    """The head's total of `metric` on the chip of cap row `row`: the row's own, else, in a report written before the row held it,
    the head of its change against main; None when neither says."""
    if row.get(metric) is not None:
        return row[metric]
    return next((moved["head"] for moved in report["changes"] if moved["chip"] == row["chip"] and moved["metric"] == metric and "part" not in moved), None)


def row_against_base(report, row, base_report, base_row):
    """(the cap row of `row`'s head against `base_row`'s head, the change of its firmware flash), or (None, why there is no comparison)."""
    if "basis" in base_row or "basis" in row:
        return None, "a report before #5443 judged the chip on its LumiLang objects, not the linked image"
    now, was = head_total(report, row, "flash"), head_total(base_report, base_row, "flash")
    if now is None or was is None:
        return None, f"{'this report' if now is None else 'the base report'} holds no flash total of it"
    library, base_library = (side["head"] + side["lumilang_data"] + side["lvgl_data"] for side in (row, base_row))
    compared = {**row, "main": base_row["head"], "data_main": base_row["lumilang_data"] + base_row["lvgl_data"]}
    return (compared, (now - library) - (was - base_library)), None


def against_base(report, base_report):
    """(`report` with its cap rows read against the head `base_report` measured instead of main, {chip: its firmware flash change}, [why a chip has no
    comparison]). Both are a pull request's size report; the base's is of the commit `report` was merged onto. A row's `main` is then the base's figure.
    @req CI-52"""
    base_rows = {row["chip"]: row for row in base_report.get("cap", [])}
    rows, firmware, missing = [], {}, []
    for row in report.get("cap", []):
        chip = row["chip"]
        if chip in base_rows:
            found, why = row_against_base(report, row, base_report, base_rows[chip])
        else:
            found, why = None, f"no figure in the base's report: {base_report['not_measured'].get(chip, NO_FIGURES)}"
        if found:
            rows.append(found[0])
            firmware[chip] = found[1]
        else:
            missing.append(f"{chip}: {why}")
    return {**report, "cap": rows}, firmware, missing


def report_in_log(lines):
    """The report the `size report` job printed (command_report), from the lines of its log without their timestamps, or None."""
    for index, line in enumerate(lines):
        if MARKER_LINE.match(line):
            return parse_comment("\n".join(lines[index:]))
    return None


def _chip_order(chip):
    return (sizerecords.CHIPS.index(chip) if chip in sizerecords.CHIPS else len(sizerecords.CHIPS), chip)


def body_lines(body, label):
    """The lines of a PR body that start `label:`, in any case."""
    return [line.strip() for line in (body or "").splitlines() if line.strip().lower().startswith(label + ":")]


def cap_rows(report):
    """Per chip the report judged: main's LumiLang plus LVGL code, the change, the sum after, the cap and the room before and after, and the
    data the cap leaves out (main's, the head's LumiLang part and LVGL part)."""
    return [{"chip": row["chip"], "main": row["main"], "change": row["head"] - row["main"], "after": row["head"], "cap": row["cap"],
             "room_before": row["cap"] - row["main"], "room_after": row["cap"] - row["head"], "data_main": row.get("data_main", 0),
             "lumilang_data": row.get("lumilang_data", 0), "lvgl_data": row.get("lvgl_data", 0)}
            for row in report.get("cap", [])]


def cap_check(rows, labels, body, base_name="main"):
    """The ceiling over cap_rows: (problems, loud). No raise on any chip needs nothing, whatever the room. A raise needs the owner's
    go, a `Cause:` line and room under the cap on every chip; `critical-fix` with a `Critical:` line stands in for all three, said loudly."""
    raised = [row["chip"] for row in rows if row["change"] > 0]
    over = [row for row in rows if row["room_after"] < 0]
    names = {label.lower() for label in labels}
    if not raised:
        return [], []
    if CRITICAL_LABEL in names:
        why = body_lines(body, "critical")
        by = ", ".join(f"{-row['room_after']:,} B on {row['chip']}" for row in over) or "0 B"
        return ([], [f"{CRITICAL_LABEL}: allowed over the cap by {by}, reason from the body line {why[0]}"]) if why else (
            [f"the `{CRITICAL_LABEL}` label needs a `Critical: <why>` line in the body"], [])
    missing = [what for what, ok in ((f"the `{GO_LABEL}` label", GO_LABEL in names),
                                     ("a `Cause:` line in the body that says what space is freed", body_lines(body, "cause"))) if not ok]
    problems = [f"LumiLang + LVGL code is raised on {', '.join(raised)}: it needs " + " and ".join(missing)] if missing else []
    return problems + [f"{row['chip']}: {row['after']:,} B after the change ({base_name} {row['main']:,} B, {row['change']:+,} B) is {-row['room_after']:,} B "
                       f"over the cap of {row['cap']:,} B: free the space first, `{GO_LABEL}` does not lift the cap" for row in over], []


def data_lines(rows, base_name="main"):
    """A line per chip for the data the cap leaves out, so what it grows by stays visible though nothing holds it."""
    return [f"{row['chip']}: data, not capped: {sizerecords.bytes_text(row['lumilang_data'] + row['lvgl_data'])} (LumiLang {sizerecords.bytes_text(row['lumilang_data'])} + LVGL "
            f"{sizerecords.bytes_text(row['lvgl_data'])}; {base_name} {sizerecords.bytes_text(row['data_main'])}, "
            f"{sizerecords.bytes_text(row['lumilang_data'] + row['lvgl_data'] - row['data_main'], True)})" for row in rows if row["lumilang_data"] + row["lvgl_data"] or row["data_main"]]


def cap_text(rows, base_name="main"):
    """The rows as a markdown table, in bytes, and under it the data the cap leaves out: what the comment and prgate's row both print."""
    heads = ("chip", base_name, "change", "after", "cap", "room before", "room after")
    lines = ["| " + " | ".join(heads) + " |", "|---|" + "---:|" * 6]
    for row in rows:
        cells = [sizerecords.bytes_text(row["main"]), sizerecords.bytes_text(row["change"], row["change"] != 0), sizerecords.bytes_text(row["after"]),
                 sizerecords.bytes_text(row["cap"])] + [sizerecords.bytes_text(row[key], row[key] < 0) for key in ("room_before", "room_after")]
        lines.append(f"| {row['chip']} | " + " | ".join(cells) + " |")
    data = data_lines(rows, base_name)
    return "\n".join(lines + [""] * bool(data) + [f"- {line}" for line in data])


def gate(report, labels, body):
    """(problems, loud): the ceiling rule on the totals, and a chip whose figures or cap are missing."""
    problems, loud = cap_check(cap_rows(report), labels, body)
    problems += ratchet_check(report)[0] if report.get("base_branch") in (None, "main") else []   # prgate asks it of a PR into main alone
    problems += [f"{chip}: {why}" for chip, why in report["not_measured"].items() if why in (NO_FIGURES, NO_CAP) or why.startswith(LEG_REASONS)]
    return problems, loud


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
        parts = [row for row in shown["changes"] if "part" in row and row["metric"] != SHADER]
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


def minimal_cell(row):
    """One chip's LumiLang-minimal flash: main -> head, a level when main has none, or not measured (MEA-22)."""
    if row is None:
        return "not measured"
    return f"{row['base']:,} -> {row['head']:,} B ({row['delta']:+,} B)" if "base" in row else f"{row['head']:,} B (level)"


def code_cell(row):
    """One chip's LumiLang + LVGL code in the shipped image, main -> head, or not built."""
    return "not built" if row is None else f"{row['main']:,} -> {row['after']:,} B ({row['change']:+,} B)"


def nothing_moved(report):
    """What a table with no rows says. With no figures to read this head against, nothing was compared, which is not the same as nothing moving:
    a report without a baseline states the absence instead of showing it as no change."""
    return ("Nothing was compared: main has published no size figures to read this head against."
            if report.get("figures_at") is None else "Nothing moved on any measured image.")


def moved_table(report):
    """The short table a reader sees: per chip whose LumiLang-minimal flash was measured, or whose LumiLang + LVGL code or image flash
    moved, the minimal image's flash and the shipped image's code before -> after and the image's change; the minimal figure leads (MEA-22)."""
    flash = {row["chip"]: row["head"] - row["base"] for row in report["changes"] if row["metric"] == "flash" and "part" not in row}
    minimal = {row["chip"]: row for row in (report.get("minimal") or {}).get("rows", []) if row["metric"] == "minimal_flash"}
    code = {row["chip"]: row for row in cap_rows(report)}
    shown = sorted(chip for chip in set(code) | set(minimal) if chip in minimal or code[chip]["change"] or flash.get(chip))
    if not shown:
        return [nothing_moved(report)]
    image = {chip: sizerecords.bytes_text(change, True) for chip, change in flash.items()}
    lines = ["| chip | minimal_flash | LumiLang + LVGL code | whole image |", "|---|---:|---:|---:|"]
    return lines + [f"| {chip} | {minimal_cell(minimal.get(chip))} | {code_cell(code.get(chip))} | {image.get(chip, 'not built')} |"
                    for chip in shown]


def shader_table(report, budget=None):
    """Per chip whose paint shader moved: each kind that moved and the total, main -> head against its budget (tools/shader_census.py). @req CAP-14"""
    import shader_census
    budget = budget or shader_census.read_budget()
    moved = [row for row in report["changes"] if row["metric"] == SHADER]
    if not moved:
        return []
    lines = ["", f"**Paint shader per kind** (object bytes of lumilang.c.obj, soft budget `benchmarks/{shader_census.BUDGET.name}`: over it warns):", "",
             "| chip | kind | main -> head | budget |", "|---|---|---:|---:|"]
    for row in moved:
        kind = row.get("part")
        limit = (budget["kinds"].get(kind, {}).get("budget", {}) if kind else budget["total"]).get(row["chip"])
        over = f", **{row['head'] - limit:,} B over**" if limit is not None and row["head"] > limit else ""
        lines.append(f"| {row['chip']} | {kind or '**total**'} | {row['base']:,} -> {row['head']:,} B ({row['delta']:+,} B) | "
                     + (f"{limit:,} B{over}" if limit is not None else "none") + " |")
    return lines


def _body(report, cut):
    data = {**report, **({"parts_cut": cut} if cut else {})}
    totals = sum("part" not in row for row in report["changes"])
    lines = [MARKER.format(head=report["head"], base=report["base"] or "none"),
             f"**size report** for `{report['head'][:8]}` against main `{(report['figures_at'] or 'none')[:8]}`", ""] + moved_table(report) + shader_table(report)
    lines += android_lines(report.get("android"))
    lines += minimal_lines(report.get("minimal"))
    lines += [""] + [f"- **{problem}**" for problem in report["problems"]]
    lines += ["", f"<details><summary>full report: {totals} total(s) and {len(report['changes']) - totals} part(s) moved on "
              f"{len(report['measured'])} measured image(s)</summary>", "",
              "Edited in place on every push; `python3 tools/sizereport.py read <pr>`.", "", "```json", compact(data), "```", ""]
    lines.append(sizerecords.render(report["changes"]) if report["changes"] else nothing_moved(report))
    if report.get("cap"):
        lines += ["", f"**LumiLang + LVGL code against the cap** (`{CAP_PATH}`; main at its base, this head):", "", cap_text(cap_rows(report))]
    lines += [""] + [f"- {chip} not measured: {why}" for chip, why in report["not_measured"].items()]
    lines += [f"- {note}" for note in report.get("notes", [])]
    if cut:
        lines.append(f"- {cut} part entries with the smallest deltas were cut to fit a comment; the job summary has them all")
    return "\n".join(lines + ["", "</details>"])


def parse_comment(body):
    """The report a size report comment holds, or None when body is not one."""
    found = MARKER_LINE.match(body or "")
    block = JSON_BLOCK.search(body or "")
    if not found or not block:
        return None
    report = json.loads(block.group(1))
    return report if report.get("schema") == SCHEMA and report.get("head") == found.group(1) else None


def posted_by_ci(comment):
    """True for a comment of CI's account, as GraphQL names it (`author`) or REST (`user`)."""
    author = comment.get("author")
    if author is not None:
        return (author.get("__typename"), author.get("login")) == ("Bot", CI_LOGIN)
    return (comment.get("user") or {}).get("login") == f"{CI_LOGIN}[bot]"


def newest_report(comments):
    """The newest size report among CI's comments, given oldest first, or None."""
    for comment in reversed(list(comments)):
        report = parse_comment(comment.get("body")) if posted_by_ci(comment) else None
        if report:
            return report
    return None


def ours(api, path):
    found, page = [], 1
    while True:
        batch = api(f"{path}?per_page=100&page={page}") or []
        found += [comment for comment in batch if posted_by_ci(comment) and MARKER_LINE.match(comment.get("body") or "")]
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
    figures, carried_notes = carry(load_figures(arguments.figures, arguments.absent), load_figures(arguments.carried), arguments.carried_from)
    report = with_leg_reasons(build_report(figures, main, arguments.head, arguments.base, caps=read_cap(arguments.cap)[0]), leg_reasons(arguments.figures))
    api = repository = None
    labels, body = [], ""
    if arguments.pr:
        api, repository = rest_client()
        report.update(base_cap_edit(api, repository, arguments.base, arguments.cap))
        pull = api(f"repos/{repository}/pulls/{arguments.pr}")
        labels, body = [label["name"] for label in pull.get("labels", [])], pull.get("body") or ""
    report["base_branch"] = os.environ.get("GITHUB_BASE_REF") or None   # of the run's event: a later retarget does not rerun CI
    report["problems"], loud = gate(report, labels, body)
    report["full_colour"] = load_full_colour(arguments.figures)
    android = load_android(arguments.figures)
    report["android"] = android_view(android, main) if android else None
    minimal = load_minimal(arguments.figures, arguments.carried)
    report["minimal"] = minimal_view(minimal, main) if minimal else None
    report["notes"] = carried_notes + base_notes(report) + loud + full_colour_notes(report["full_colour"])
    report["notes"] += [] if android else ["the Android libraries were not measured: the android job did not run or left no figures"]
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


def base_cap_edit(api, repository, base, path):
    """cap_edit() of the cap file at the merge base, read from GitHub, against the merged tree's; {} when the base's cannot be read, which
    ratchet_check() then names."""
    import base64
    try:
        found = api(f"repos/{repository}/contents/{CAP_PATH}?ref={base}")
        return cap_edit(json.loads(base64.b64decode(found["content"])), json.loads(Path(path).read_text()))
    except Exception as error:   # noqa: BLE001 - any failed read leaves the report without base caps, never without a report
        print(f"::warning::size report: the cap file at {base[:12]} could not be read: {error}", file=sys.stderr)
        return {}


def carried(previous, measured, skipped, sha, classified_from):
    """({chip: sha its figure is current at}, records) of the chips this push left no figures for: a skipped one is current at sha when its
    figure was current at the commit CI-9 classified the push from, and --previous is that commit's; any other keeps its older sha."""
    unchanged_since = bool(classified_from) and previous.get("sha") == classified_from
    at, records = {}, []
    for chip, held in previous.get("at", {}).items():
        if chip not in measured:
            at[chip] = sha if unchanged_since and chip in skipped and held == previous["sha"] else held
            records += [row for row in previous.get("records", []) if row["chip"] == chip]
    return at, records


def command_publish(arguments):
    measured, skipped, records = load_figures(arguments.figures)
    previous = json.loads(Path(arguments.previous).read_text()) if arguments.previous and Path(arguments.previous).is_file() else {}
    at, held = carried(previous, measured, skipped, arguments.sha, arguments.classified_from)
    at.update({chip: arguments.sha for chip in measured})
    records += held
    figures = {"schema": SCHEMA, "sha": arguments.sha, "at": dict(sorted(at.items())), "records": sizerecords.order(records)}
    android = load_android(arguments.figures)
    if android or previous.get("android"):
        figures["android"] = {"sha": arguments.sha, "records": sizerecords.order(android)} if android else previous["android"]
    figures.update(minimal_published(load_minimal(arguments.figures), previous.get("minimal"), arguments.sha))
    Path(arguments.out).parent.mkdir(parents=True, exist_ok=True)
    Path(arguments.out).write_text(json.dumps(figures, indent=0))
    print(f"published the figures of {len(at)} image(s) at {arguments.sha[:12]}: "
          + ", ".join(f"{chip} at {sha[:8]}" for chip, sha in figures["at"].items()))
    lines, problems = main_cap(measured, chip_sums(records), {chip: sum(found) for chip, found in data_figures(records).items()}, *read_cap(arguments.cap))
    print("\n".join(lines))
    for problem in problems:
        print(f"::error::size cap: {problem}")
    return 1 if problems else 0


def main_cap(measured, sums, data, caps, allowed):
    """(a line per chip, the problems): the chips measured in a push of main, each LumiLang plus LVGL code sum against its cap plus its exceptions;
    `data` is each chip's flash the cap leaves out, printed beside it."""
    lines, problems = [], []
    for chip in sorted(measured, key=_chip_order):
        if chip not in sums or chip not in caps:
            problems.append(f"{chip}: {NO_FIGURES if chip not in sums else NO_CAP}")
            continue
        room, exceptions = allowed[chip] - sums[chip], allowed[chip] - caps[chip]
        lines.append(f"{chip}: LumiLang + LVGL code {sums[chip]:,} B, cap {caps[chip]:,} B + exceptions {exceptions:,} B, room {room:,} B"
                     f"; data, not capped: {data.get(chip, 0):,} B")
        if room < 0:
            problems.append(f"{chip}: LumiLang + LVGL code {sums[chip]:,} B is {-room:,} B over its cap of {caps[chip]:,} B plus {exceptions:,} B of recorded "
                            f"exceptions: free the space, or a person records the exception in {CAP_PATH}")
    return lines, problems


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


def wait_until(ready, limit, pause=time.sleep):
    """Seconds waited, WAIT_STEP at a time, until ready() or `limit`."""
    waited = 0
    while waited < limit and not ready():
        pause(WAIT_STEP)
        waited += WAIT_STEP
    return waited


def wait_for_base(api, repository, base, pause=time.sleep):
    """Seconds waited for main's figures of `base`: only while its run is still building, and for at most WAIT_SECONDS."""
    return wait_until(lambda: figures_runs(api, repository, base) or not building(api, repository, base), WAIT_SECONDS, pause)


def artifact_ready(api, repository, run, name, job):
    """True once run's artifact `name` exists or its job `job` has ended; a job the run lacks is warned of, since a renamed job would
    otherwise drop its figures from the report unnoticed."""
    found = (api(f"repos/{repository}/actions/runs/{run}/artifacts?name={name}&per_page=10") or {}).get("artifacts", [])
    if any(not artifact.get("expired") for artifact in found):
        return True
    jobs = [found_job for found_job in (api(f"repos/{repository}/actions/runs/{run}/jobs?filter=latest&per_page=100") or {}).get("jobs", [])
            if found_job.get("name") == job]
    if not jobs:
        print(f"::warning::size report: run {run} has no job named {job!r}, so {name} is not waited for", file=sys.stderr)
    return all(found_job.get("status") == "completed" for found_job in jobs)


def wait_for_artifact(api, repository, run, name, job, pause=time.sleep):
    """Seconds waited for run's artifact `name`: while job `job` is queued or running, at most ARTIFACT_WAIT_SECONDS."""
    def ready():
        try:
            return artifact_ready(api, repository, run, name, job)
        except Exception as error:   # noqa: BLE001 - one failed read is a poll that saw nothing yet, never a lost report
            print(f"::warning::size report: reading run {run}'s {name} failed, polling on: {error}", file=sys.stderr)
            return False
    return wait_until(ready, ARTIFACT_WAIT_SECONDS, pause)


def command_wait_artifact(arguments):
    api, repository = rest_client()
    waited = wait_for_artifact(api, repository, arguments.run, arguments.name, arguments.job)
    print(f"waited {waited} s for {arguments.name} of run {arguments.run} ({arguments.job})")
    if waited >= ARTIFACT_WAIT_SECONDS:
        print(f"::warning::size report: {arguments.job} left no {arguments.name} within {ARTIFACT_WAIT_SECONDS} s; the report goes without it")
    return 0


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


def command_check_cap(arguments):
    """The cap file's own figures, checked in a step of its own. A cap edit that records no lowering fails here, where the message names the chip and
    both figures, and the head is still measured and its report still published: a check with a data fault to report is not a tool that cannot run.
    A file that cannot be read or parsed fails too, because then nothing was checked. @req CI-53"""
    path = Path(arguments.cap)
    try:
        data = json.loads(path.read_text())
    except (OSError, ValueError) as error:
        print(f"::error::flash cap: {path} could not be read, so its arithmetic went unchecked: {error}", file=sys.stderr)
        return 1
    problems = cap_problems(data)
    for problem in problems:
        print(f"::error::flash cap: {problem}", file=sys.stderr)
    print(f"flash cap: {len(data.get('chips', {}))} image(s) in {path}, {len(problems)} problem(s)")
    return 1 if problems else 0


def command_read(arguments):
    api, repository = rest_client()
    pull = api(f"repos/{repository}/pulls/{arguments.pr}")
    found = ours(api, f"repos/{repository}/issues/{arguments.pr}/comments")
    report = newest_report(found)
    state = {"pr": arguments.pr, "pr_head": pull["head"]["sha"], "current": bool(report) and report["head"] == pull["head"]["sha"],
             "report": report}
    if arguments.format == "json":
        print(json.dumps(state, indent=1))
    elif not report:
        print(f"#{arguments.pr}: no size report comment")
    else:
        print(f"#{arguments.pr}: size report for {report['head'][:8]} ({'current' if state['current'] else 'STALE: the head is ' + state['pr_head'][:8]})")
        print(sizerecords.render(report["changes"]) if report["changes"] else "nothing moved")
        print(cap_text(cap_rows(report)) if report.get("cap") else "no cap table: this report predates the ceiling (CI-53); rerun the `size report` job")
        for problem in report["problems"]:
            print(f"- {problem}")
    return 0 if state["current"] else 1


class RatchetRefused(Exception):
    pass


def _refused(function):
    try:
        function()
    except RatchetRefused:
        return True
    return False


# --- the flash cap's saving rule ------------------------------------------------------------------------------------

def write_flash_cap(data):
    """The flash cap file's text: one line for each chip and each ledger or exception entry, as it is kept."""
    def lines(key, value):
        if isinstance(value, dict) and key == "chips":
            inner = ",\n".join(f"  {json.dumps(chip)}: {json.dumps(row)}" for chip, row in value.items())
            return f' "{key}": {{\n{inner}\n }}'
        if isinstance(value, list) and value:
            return f' "{key}": [\n' + ",\n".join(f"  {json.dumps(entry)}" for entry in value) + "\n ]"
        return f" {json.dumps(key)}: {json.dumps(value)}"
    return "{\n" + ",\n".join(lines(key, value) for key, value in data.items()) + "\n}\n"


def ratchet(data, savings, number, base, sha=None):
    """The cap file `data` with each chip's cap set to the base's less the saving rule's lowering over `savings` {chip: bytes saved}, and the
    base's ledger plus one entry for pull request `number`: built from `base` (main's file), so a merge of main and a rerun never take a saving
    twice or keep a stale one. Refused when the base's ledger already lists the PR."""
    base_ledger = base.get(RATCHETS, [])
    if any(entry.get("pr") == number for entry in base_ledger):
        raise RatchetRefused(f"#{number} is already in the ratchet ledger at the base: its saving lowered the cap once")
    unknown = sorted(set(savings) - set(base["chips"]))
    if unknown:
        raise RatchetRefused(f"no cap for {', '.join(unknown)} in {CAP_PATH}")
    data = json.loads(json.dumps(data))
    lowered = {chip: by for chip, saving in savings.items() if (by := ratchet_bytes(-saving))}
    for chip, row in base["chips"].items():
        if chip in data["chips"]:
            data["chips"][chip]["cap"] = row["cap"] - lowered.get(chip, 0)
    data[RATCHETS] = list(base_ledger) + ([{"pr": number, **({"sha": sha} if sha else {}), "saved": {chip: savings[chip] for chip in lowered},
                                                       "lowered": lowered}] if lowered else [])
    return data, lowered


def report_savings(number):
    """{chip: bytes saved} from CI's newest size report of pull request `number`, which must be for the PR's head; a chip that rose saves nothing."""
    api, repository = rest_client()
    report = newest_report(ours(api, f"repos/{repository}/issues/{number}/comments"))
    head = (api(f"repos/{repository}/pulls/{number}") or {}).get("head", {}).get("sha")
    if not report or report["head"] != head:
        raise RatchetRefused(f"#{number} has no size report for its head {str(head)[:8]}: wait for or rerun the `size report` job")
    return {row["chip"]: -row["change"] for row in cap_rows(report) if row["change"] < 0}


def parse_savings(text):
    """{chip: bytes saved} of `CHIP=BYTES,...`; refused when a pair is not that, or a figure is negative."""
    savings = {}
    for pair in filter(None, (part.strip() for part in text.split(","))):
        chip, _, figure = pair.partition("=")
        if not figure.strip().isdigit():
            raise RatchetRefused(f"--saving takes CHIP=BYTES saved, comma-separated: {pair!r} is not that")
        savings[chip.strip()] = int(figure)
    return savings


def ratchet_main(arguments):
    try:
        return command_ratchet(arguments)
    except RatchetRefused as why:
        print(f"sizereport ratchet: {why}", file=sys.stderr)
        return 1


def command_ratchet(arguments):
    path = Path(arguments.cap or CAP_FILE)
    if arguments.from_report:
        savings = report_savings(arguments.pr)
    else:
        savings = parse_savings(arguments.saving)
    shown = subprocess.run(["git", "show", f"{arguments.base}:{CAP_PATH}"], capture_output=True, text=True, cwd=ROOT)
    if shown.returncode:
        raise RatchetRefused(f"cannot read {CAP_PATH} at {arguments.base}: {shown.stderr.strip()}")
    before = json.loads(path.read_text())
    after, lowered = ratchet(before, savings, arguments.pr, json.loads(shown.stdout), arguments.sha)
    path.write_text(write_flash_cap(after))
    for chip in after["chips"]:
        was, now = before["chips"][chip]["cap"], after["chips"][chip]["cap"]
        print(f"{chip}: saved {savings.get(chip, 0):,} B, cap {was:,} -> {now:,} B ({now - was:+,} B)")
    print(f"{path.relative_to(ROOT) if path.is_relative_to(ROOT) else path}: {len(lowered)} cap(s) lowered for #{arguments.pr}")
    return 0


def selftest_ratchet_helper():
    """The saving rule's helper: (what, held) pairs."""
    base = {"schema": 1, "chips": {"a": {"lumilang_code": 1, "cap": 10_000}, "b": {"lumilang_code": 1, "cap": 20_000}}, "exceptions": []}
    once, lowered = ratchet(base, {"a": 4825, "b": 256}, 5, base)
    twice = ratchet(once, {"a": 4825, "b": 257}, 5, base)[0]
    moved = {**base, "chips": {**base["chips"], "a": {"lumilang_code": 1, "cap": 9_000}}, "ratchets": [{"pr": 4, "lowered": {"a": 1000}}]}
    merged = ratchet({**moved, "ratchets": moved["ratchets"] + once["ratchets"]}, {"a": 4825}, 5, moved)[0]
    return [
        ("a saving of 4,825 B lowers by 1,930 B, one of 256 B by nothing, and the ledger names the PR",
         lowered == {"a": 1930} and once["chips"]["a"]["cap"] == 8070 and once["chips"]["b"]["cap"] == 20_000
         and once["ratchets"] == [{"pr": 5, "saved": {"a": 4825}, "lowered": {"a": 1930}}]),
        ("run again in the same tree it replaces its own entry, never lowering twice",
         twice["chips"]["a"]["cap"] == 8070 and twice["chips"]["b"]["cap"] == 19_898 and len(twice["ratchets"]) == 1),
        ("after a merge of main that kept main's cap line it lowers from main's cap, keeping main's ledger first",
         merged["chips"]["a"]["cap"] == 7070 and [entry["pr"] for entry in merged["ratchets"]] == [4, 5]),
        ("a PR the base's ledger already lists is refused: a stale saving is not applied twice", _refused(lambda: ratchet(once, {"a": 4825}, 5, once))),
        ("a chip with no cap is refused", _refused(lambda: ratchet(base, {"c": 1000}, 5, base))),
        ("a saving that is not CHIP=BYTES is refused, not a traceback", parse_savings("a=4825, b=10,") == {"a": 4825, "b": 10}
         and _refused(lambda: parse_savings("a")) and _refused(lambda: parse_savings("a=4,825")) and _refused(lambda: parse_savings("a=-5"))),
        ("the file keeps its layout: one line per chip", write_flash_cap(once).count("\n") == 11 and '  "a": {"lumilang_code": 1, "cap": 8070}' in write_flash_cap(once)),
    ]


# --- selftest ------------------------------------------------------------------------------------------------------

HEAD, BASE, OLDER = "a" * 40, "b" * 40, "c" * 40


def _figures(chip, lumilang_engine=22899, lvgl_label=4000, extra=None, lumilang_data=0, lvgl_data=0):
    """The records of a made-up image: LumiLang's parts and LVGL's, the code of each total (the total less `lumilang_data` and `lvgl_data`), and flash."""
    lumilang = {"lumilang.c": lumilang_engine, "lumilang_words.c": 8560, **(extra or {})}
    rows = sizerecords.part_records(chip, "lumilang", lumilang) + sizerecords.part_records(chip, "lvgl", {"widget-label": lvgl_label})
    rows += [sizerecords.record(chip, "lumilang_code", sum(lumilang.values()) - lumilang_data), sizerecords.record(chip, "lvgl_code", lvgl_label - lvgl_data)]
    return rows + [sizerecords.record(chip, "flash", 2_000_000 + lumilang_engine + lvgl_label)]


def _objects(chip, code):
    """The LumiLang objects' records main published for a chip before #5443: `code` B in all, 17,000 B of it in luminode.c.obj."""
    return sizerecords.part_records(chip, OBJECTS, {"lumilang.c.obj": code - 17000, "luminode.c.obj": 17000})


def _posted(number, body, login=f"{CI_LOGIN}[bot]"):
    """A comment as REST lists it."""
    return {"id": number, "user": {"login": login}, "body": body}


class FakeApi:
    def __init__(self, comments=()):
        self.comments, self.writes = [dict(comment) for comment in comments], []

    def __call__(self, path, method="GET", data=None):
        if method == "GET":
            return list(self.comments)
        self.writes.append((method, path))
        if method == "POST":
            self.comments.append(_posted(100 + len(self.comments), data["body"]))
        if method == "PATCH":
            next(comment for comment in self.comments if path.endswith(f"/{comment['id']}"))["body"] = data["body"]
        if method == "DELETE":
            self.comments = [comment for comment in self.comments if not path.endswith(f"/{comment['id']}")]
        return None


SELF_MAIN = {"sha": BASE, "at": {"esp32s3": BASE, "esp32p4": BASE},
             "records": _figures("esp32s3") + _figures("esp32p4") + _objects("esp32s3", 30000) + _objects("esp32p4", 30000)}
SELF_CAPS = {"esp32s3": 35500, "esp32p4": 35500}   # main's LumiLang code 31,459 B plus LVGL code 4,000 B is 35,459 B: 41 B of room


def _self_head():
    """The made-up head: esp32s3 with LumiLang's engine part +400 B and a new part +40 B, esp32p4 unmoved, esp32c3-4mb skipped."""
    return (["esp32s3", "esp32p4"], ["esp32c3-4mb"], _figures("esp32s3", lumilang_engine=23300, extra={"lumilang_new.inc": 40}) + _figures("esp32p4"))


def selftest_report():
    """(the made-up report, the comparison cases)."""
    report = build_report(_self_head(), SELF_MAIN, HEAD, BASE, ["esp32s3", "esp32p4", "esp32c3-4mb", "esp32-4mb"], SELF_CAPS)
    moved = {(row["chip"], row["metric"], row.get("part")): row for row in report["changes"]}
    unmoved = build_report((["esp32s3"], [], _figures("esp32s3", lumilang_engine=23199, extra={"lumilang_words.c": 8260})), SELF_MAIN, HEAD, BASE, ["esp32s3"], SELF_CAPS)
    return {**report, "problems": gate(report, [], "")[0]}, [
        ("only what moved is listed", set(moved) == {("esp32s3", "lumilang", None), ("esp32s3", "lumilang", "lumilang.c"), ("esp32s3", "lumilang_code", None),
                                                     ("esp32s3", "lumilang", "lumilang_new.inc"), ("esp32s3", "flash", None)}),
        ("a new part's base is 0", moved[("esp32s3", "lumilang", "lumilang_new.inc")]["base"] == 0),
        ("a chip that did not move is measured, not listed", "esp32p4" in report["measured"]
         and not any(row["chip"] == "esp32p4" for row in report["changes"])),
        ("a skipped leg says why", report["not_measured"]["esp32c3-4mb"] == SKIPPED),
        ("a leg with no figures says so", report["not_measured"]["esp32-4mb"] == NO_FIGURES),
        ("a leg's own reason replaces the generic one, and is a problem like it",
         with_leg_reasons(build_report(([], [], []), None, HEAD, BASE, ["esp32-4mb", "esp32s3"], SELF_CAPS), {"esp32-4mb": "not built: CI-9: logic"})["not_measured"]
         == {"esp32-4mb": "not built: CI-9: logic", "esp32s3": NO_FIGURES}
         and gate({"not_measured": {"esp32-4mb": "not built: CI-9: logic"}, "cap": []}, [], "")[0] == ["esp32-4mb: not built: CI-9: logic"]),
        ("a leg the pull request's matrix left out is skipped, not missing",
         load_figures(None, "esp32-4mb esp32s3") == ([], ["esp32-4mb", "esp32s3"], [])),
        ("a skipped chip takes the figures of the run Layer B reused the panel job from, and a note names that head",
         carry(([], ["esp32s3", "esp32p4"], []), (["esp32s3"], [], _figures("esp32s3")), OLDER)[0] == (["esp32s3"], ["esp32p4"], _figures("esp32s3"))
         and OLDER[:12] in carry(([], ["esp32s3"], []), (["esp32s3"], [], _figures("esp32s3")), OLDER)[1][0]),
        ("...a carry that found no figures says so and leaves the chip with no figure, never skipped, and a measured chip is never replaced",
         "could not be carried" in carry(([], ["esp32s3"], []), ([], [], []), OLDER)[1][0]
         and carry(([], ["esp32s3"], []), ([], [], []), OLDER)[0] == ([], [], [])
         and carry((["esp32s3"], [], _figures("esp32s3", lumilang_engine=1)), (["esp32s3"], [], _figures("esp32s3")), OLDER)[0]
         == (["esp32s3"], [], _figures("esp32s3", lumilang_engine=1))),
        ("a part delta never fails", not gate(unmoved, [], "")[0]),
        ("a 24-bit image 20,000 B above the 16-bit one is a note: no change row, no problem", _full_colour_is_a_level(_self_head(), SELF_MAIN)),
    ] + selftest_report_cap(report) + selftest_base() + selftest_against_base() + selftest_log()


def selftest_report_cap(report):
    """The made-up report's cap table: LumiLang +441 B takes esp32s3 400 B over its cap, and the gate says so."""
    over = gate(report, [], "")[0]
    allowed = gate(report, [GO_LABEL], "body\nCause: CAP-9: a new part\n")[0]
    rows = {row["chip"]: row for row in cap_rows(report)}
    return [
        ("per chip: main's sum, the change, the sum after, the cap and the room before and after, in bytes",
         rows["esp32s3"] == {"chip": "esp32s3", "main": 35459, "change": 441, "after": 35900, "cap": 35500, "room_before": 41, "room_after": -400,
                             "data_main": 0, "lumilang_data": 0, "lvgl_data": 0}
         and rows["esp32p4"]["change"] == 0 and rows["esp32p4"]["room_after"] == 41),
        ("a LumiLang raise needs the label and a Cause: line", any("esp32s3" in line and GO_LABEL in line and "Cause:" in line for line in over)),
        ("with both it still fails over the cap, and says the label does not lift it",
         any("400 B over the cap of 35,500 B" in line and "does not lift" in line for line in allowed) and not any("it needs" in line for line in allowed)),
        ("the comment shows the table", "| esp32s3 | 35,459 B | +441 B | 35,900 B | 35,500 B | 41 B | -400 B |" in comment_body(report)),
    ]


def selftest_base():
    """The comparison base: an inexact one is said, none is a note, a chip's older figure is not compared."""
    head, older = _self_head(), build_report(_self_head(), {**SELF_MAIN, "sha": OLDER}, HEAD, BASE, caps=SELF_CAPS)
    none = build_report(head, None, HEAD, BASE, caps=SELF_CAPS)
    return [
        ("an inexact base is said, not failed", any("not the merge base" in line for line in base_notes(older))
         and not [line for line in gate(older, [], "")[0] if "merge base" in line]),
        ("no main figures is a note, not a problem", base_notes(none)[0].startswith("base unavailable")
         and not [line for line in gate(none, [], "")[0] if "base" in line]),
        ("a chip whose main figure is from an older push is not compared, and says so", _older_chip(head, SELF_MAIN)),
    ]


FEATURE, OTHER_MAIN = "d" * 40, "e" * 40


def _feature_figures(engine, flash=0):
    """An esp32s3 leg whose LumiLang engine part is `engine` B, with `flash` B of flash beside what the engine adds."""
    records = _figures("esp32s3", lumilang_engine=engine, lumilang_data=700)
    for row in records:
        if row["metric"] == "flash":
            row["head"] += flash
    return records


def _report_against(records, main_records, head, base, main_sha):
    """The report of a leg with `records` against main's `main_records` published at `main_sha`."""
    built = (["esp32s3"], [], records) if records else ([], ["esp32s3"], [])
    return build_report(built, {"sha": main_sha, "at": {"esp32s3": main_sha}, "records": main_records}, head, base, ["esp32s3"], {"esp32s3": 40000})


def _older_rows(report):
    """`report` as one written before its cap rows held the head's flash total."""
    return {**report, "cap": [{key: value for key, value in row.items() if key != "flash"} for row in report["cap"]]}


def selftest_against_base():
    """A pull request into a branch, through two reports against two different mains, must read as its head read directly against the branch. @req CI-52"""
    first_main, later_main = _feature_figures(22000), _feature_figures(22100, flash=5000)
    branch, head = _feature_figures(23000, flash=900), _feature_figures(23030, flash=1300)
    base_report = _report_against(branch, first_main, FEATURE, OLDER, OLDER)
    report = _report_against(head, later_main, HEAD, FEATURE, OTHER_MAIN)
    direct = _report_against(head, branch, HEAD, FEATURE, FEATURE)
    moved = {row["metric"]: row["delta"] for row in direct["changes"] if "part" not in row}
    wanted = ({key: direct["cap"][0][key] for key in ("main", "head", "data_main")}, moved["flash"] - moved["lumilang"])

    def read(found):
        compared, firmware, missing = found
        return ({key: compared["cap"][0][key] for key in ("main", "head", "data_main")}, firmware["esp32s3"]) if not missing else missing

    on_objects = {**base_report, "cap": [{**base_report["cap"][0], "basis": "LumiLang objects, not the linked image"}]}
    unbuilt = {**base_report, "cap": [], "not_measured": {"esp32s3": SKIPPED}}
    unmoved = _older_rows(_report_against(later_main, later_main, HEAD, FEATURE, OTHER_MAIN))
    return [
        ("two reports against two mains give the head's figures against the base's, as a direct comparison does: +30 B code, +400 B firmware flash",
         read(against_base(report, base_report)) == wanted and wanted[0]["head"] - wanted[0]["main"] == 30 and wanted[1] == 400),
        ("...and so do reports written before their rows held the head's totals", read(against_base(_older_rows(report), _older_rows(base_report))) == wanted),
        ("main's own comparison reads +930 B of code for the same head, so the base is what is compared", report["cap"][0]["head"] - report["cap"][0]["main"] == 930),
        ("a chip the base's run did not build has no comparison, and its reason is the base's",
         against_base(report, unbuilt)[2] == [f"esp32s3: no figure in the base's report: {SKIPPED}"]),
        ("a linked head is not read against a base report judged on its LumiLang objects", "LumiLang objects" in against_base(report, on_objects)[2][0]),
        ("an older report whose flash did not move against its main holds no flash total: no comparison", "no flash total" in against_base(unmoved, base_report)[2][0]),
    ]


def selftest_log():
    """prgate may read a base's report from the `size report` job's log: what command_report prints must parse back."""
    printed, saved = io.StringIO(), {name: os.environ.pop(name, None) for name in ("GITHUB_STEP_SUMMARY", "GITHUB_BASE_REF")}
    os.environ["GITHUB_BASE_REF"] = "app-host-2"
    try:
        with tempfile.TemporaryDirectory() as directory, contextlib.redirect_stdout(printed):
            main(["report", "--figures", directory, "--head", HEAD, "--base", BASE])
    finally:
        del os.environ["GITHUB_BASE_REF"]
        os.environ.update({name: value for name, value in saved.items() if value is not None})
    found = report_in_log(["Run python3 tools/sizereport.py report"] + printed.getvalue().splitlines())
    return [("the report a `size report` job prints is read back from its log", bool(found) and (found["head"], found["base"]) == (HEAD, BASE)),
            ("...and names the base branch of its run", bool(found) and found["base_branch"] == "app-host-2"),
            ("a log without one gives None", report_in_log(["Run python3 tools/sizereport.py selftest"]) is None)]


def _full_colour_is_a_level(head, main):
    """A full-colour leg file reaches the notes alone: `measured`, `changes` and the gate read the same as without it. @req CAP-11"""
    import tempfile
    sixteen = next(row["head"] for row in head[2] if row["chip"] == "esp32s3" and row["metric"] == "flash" and "part" not in row)
    entry = {"chip": "esp32s3", "depth": 24, "flash": sixteen + 20_000, "image_bytes": 2_100_000, "lvgl": 130_000}
    with tempfile.TemporaryDirectory() as directory:
        Path(directory, "sizes-a.json").write_text(json.dumps({"schema": 1, "measured": head[0], "records": head[2]}))
        Path(directory, "sizes-b.json").write_text(json.dumps({"schema": 1, "measured": [], "full_colour": [entry]}))
        with_entry = build_report(load_figures(directory), main, HEAD, BASE, caps=SELF_CAPS)
        notes = full_colour_notes(load_full_colour(directory))
    alone = build_report((head[0], [], head[2]), main, HEAD, BASE, caps=SELF_CAPS)
    return (len(notes) == 1 and "flash 2" in notes[0] and "not comparable" in notes[0]
            and with_entry["measured"] == alone["measured"] and with_entry["changes"] == alone["changes"]
            and gate(with_entry, [], "") == gate(alone, [], ""))


def _older_chip(head, main):
    """esp32p4's main figure carried from an older push (its leg left none): the head is not read against it; esp32s3's is."""
    report = build_report(head, {**main, "at": {"esp32s3": BASE, "esp32p4": OLDER}}, HEAD, BASE, caps=SELF_CAPS)
    return (report["measured"] == ["esp32s3"] and report["not_measured"]["esp32p4"] == OLD_MAIN_FIGURE.format(sha=OLDER[:12])
            and not any(row["chip"] == "esp32p4" for row in report["changes"]))


def _gated(moves, caps, labels=(), body="", chips=None):
    """gate()'s (problems, loud) for chips whose LumiLang engine part and LVGL label part moved by `moves` {chip: (lumilang, lvgl)} against `caps`."""
    chips = chips or list(caps)
    records = [row for chip in chips for row in _figures(chip, 22899 + moves.get(chip, (0, 0))[0], 4000 + moves.get(chip, (0, 0))[1])]
    main = {**SELF_MAIN, "at": dict.fromkeys(chips, BASE), "records": [row for chip in chips for row in _figures(chip)]}
    report = build_report((chips, [], records), main, HEAD, BASE, chips, caps)
    return gate(report, labels, body), report


def _problems(moves, caps, labels=(), body=""):
    return _gated(moves, caps, labels, body)[0][0]


def selftest_cap():
    """The ceiling's rules for a pull request, one by one (CI-53); `tools/prgate.py selftest` holds the row that reads them."""
    cause, one, room = "x\nCause: CI-53: the room the cleanup freed\n", {"esp32s3": (1, 0)}, {"esp32s3": 35500}   # 41 B of room
    over_cap = _problems({"esp32s3": (50, 0)}, room, [GO_LABEL], cause)
    both = _problems(one, {"esp32s3": 35500, "esp32p4": 35400}, [GO_LABEL], cause)   # p4's main sum is 59 B over its cap
    return [
        ("no raise passes with no label and no line, even on a chip main has left over its cap",
         _problems({"esp32s3": (-100, 0)}, {"esp32s3": 100}) == [] and _problems({}, SELF_CAPS) == []),
        ("an LVGL saving pays for LumiLang growth: +300 and -400 is -100", _problems({"esp32s3": (300, -400)}, room) == []),
        ("a raise of one byte, in room, needs the label and a Cause: line", len(_problems(one, room)) == 1
         and GO_LABEL in _problems(one, room)[0] and "Cause:" in _problems(one, room)[0]),
        ("...the label alone is not enough", "Cause:" in _problems(one, room, [GO_LABEL])[0] and GO_LABEL not in _problems(one, room, [GO_LABEL])[0]),
        ("...with both, in room, it passes", _problems(one, room, [GO_LABEL], cause) == []),
        ("a raise past the cap fails with the label and the line, by the bytes it is over", len(over_cap) == 1
         and "9 B over the cap of 35,500 B" in over_cap[0]),
        ("the cap holds on every chip: a raise on one fails while another sits over its cap", any("esp32p4" in line and "59 B over" in line for line in both)),
    ]


def selftest_critical():
    """A critical fix passes over the cap only with its line, loudly; a chip with no cap is not judged (CI-53)."""
    room, raised = {"esp32s3": 35500}, {"esp32s3": (50, 0)}
    loud = _gated(raised, room, [CRITICAL_LABEL], "x\nCritical: a boot loop on every board\n")[0]
    no_cap = _gated({}, {}, chips=["esp32s3"])
    return [
        ("critical-fix without a Critical: line is refused", "Critical:" in _problems(raised, room, [CRITICAL_LABEL])[0]),
        ("critical-fix with the line passes over the cap, loudly: the bytes, the chip and the reason", loud[0] == []
         and loud[1] == ["critical-fix: allowed over the cap by 9 B on esp32s3, reason from the body line Critical: a boot loop on every board"]),
        ("critical-fix that raises nothing says nothing", _gated({}, room, [CRITICAL_LABEL])[0] == ([], [])),
        ("a chip with no cap is not judged and is a problem", no_cap[1]["measured"] == [] and no_cap[1]["not_measured"]["esp32s3"] == NO_CAP
         and any(NO_CAP in line for line in no_cap[0][0])),
    ]


def selftest_main_cap():
    """Main's check: each chip measured in a push against its cap plus its recorded exceptions (CI-53); the cap file's own figures are check-cap's."""
    room = {"esp32s3": 35500}
    with tempfile.TemporaryDirectory() as directory:
        Path(directory, "cap.json").write_text(json.dumps({"chips": {"esp32s3": {"cap": 100}}, "exceptions": [
            {"pr": 1, "chips": ["esp32s3"], "bytes": 5, "reason": "a boot loop"}, {"pr": 2, "chips": ["esp32s3"], "bytes": 7, "reason": "a crash"}]}))
        excepted = read_cap(Path(directory, "cap.json"))
    over = main_cap(["esp32s3"], {"esp32s3": 35600}, {}, room, room)[1]
    return [
        ("main in room passes, with its room and its uncapped data printed", main_cap(["esp32s3"], {"esp32s3": 35459}, {"esp32s3": 9060}, room, room) == (
            ["esp32s3: LumiLang + LVGL code 35,459 B, cap 35,500 B + exceptions 0 B, room 41 B; data, not capped: 9,060 B"], [])),
        ("main over its cap fails, naming the bytes", len(over) == 1 and "100 B over" in over[0]),
        ("main over its cap by what its exceptions record passes", main_cap(["esp32s3"], {"esp32s3": 35600}, {}, room, {"esp32s3": 35700})[1] == []),
        ("a chip not measured in the push is not judged", main_cap([], {"esp32p4": 99999}, {}, room, room) == ([], [])),
        ("a measured chip with no sum, or no cap, is a problem", main_cap(["esp32s3"], {}, {}, room, room)[1] == [f"esp32s3: {NO_FIGURES}"]
         and main_cap(["esp32s3"], {"esp32s3": 1}, {}, {}, {})[1] == [f"esp32s3: {NO_CAP}"]),
        ("exceptions add to their chip's cap", excepted == ({"esp32s3": 100}, {"esp32s3": 112})),
    ]


def _data_report(head, labels=(), body="", old_main=False):
    """(the report, its gate's problems) of esp32s3 whose head is `_figures(**head)`, against a main whose LumiLang has 8,560 B and LVGL 500 B of data: main's
    code is 26,399 B against a cap of 26,400 B (1 B of room). old_main leaves the code totals out of main's figures, as before they were published."""
    records = _figures("esp32s3", lumilang_data=8560, lvgl_data=500)
    main = {**SELF_MAIN, "at": {"esp32s3": BASE}, "records": [row for row in records if not (old_main and row["metric"].endswith("_code") and row["metric"] != "flash_code")]}
    report = build_report((["esp32s3"], [], _figures("esp32s3", **head)), main, HEAD, BASE, ["esp32s3"], {"esp32s3": 26400})
    return report, gate(report, labels, body)[0]


def selftest_data():
    """The cap holds the executable sections alone: all data is left out of it and shown beside it, never capped (CI-53)."""
    grown = _data_report({"extra": {"lumilang_words.c": 8860}, "lumilang_data": 8860, "lvgl_data": 500})
    shrunk = _data_report({"lumilang_engine": 22899, "lvgl_label": 3900, "lumilang_data": 8560, "lvgl_data": 400})
    mixed = _data_report({"lumilang_engine": 22939, "extra": {"lumilang_words.c": 8860}, "lumilang_data": 8860, "lvgl_data": 500})
    rows, line = cap_rows(grown[0])[0], data_lines(cap_rows(grown[0]))
    return [
        ("a change that grows data by 300 B and no code raises nothing: the change is 0, the room 1 B, no problem",
         rows["change"] == 0 and rows["room_after"] == 1 and grown[1] == []),
        ("...the data is shown beside the table, LumiLang's and LVGL's, with main's and the growth, and the comment says it",
         line == ["esp32s3: data, not capped: 9,360 B (LumiLang 8,860 B + LVGL 500 B; main 9,060 B, +300 B)"] and line[0] in comment_body(grown[0])),
        ("code that grows beside it is charged alone: +40 B of code, +340 B of flash", cap_rows(mixed[0])[0]["change"] == 40),
        ("a saving in LVGL that moves flash but not code raises nothing: 100 B less of LVGL, all of it data, changes no code",
         cap_rows(shrunk[0])[0]["change"] == 0 and cap_rows(shrunk[0])[0]["lvgl_data"] == 400 and cap_rows(shrunk[0])[0]["data_main"] == 9060),
        ("main's figures from before the code totals were published are no reference: the chip is not judged, and says why",
         _data_report({}, old_main=True)[0]["not_measured"] == {"esp32s3": NO_MAIN_CODE}),
        ("a head without the code totals is not judged either, and the gate names it",
         build_report((["esp32s3"], [], [row for row in _figures("esp32s3") if row["metric"] != "lvgl_code"]), SELF_MAIN, HEAD, BASE,
                      ["esp32s3"], SELF_CAPS)["not_measured"] == {"esp32s3": NO_FIGURES}),
        ("a data figure needs all four totals of its chip", data_figures([row for row in _figures("esp32s3") if row["metric"] != "lumilang"]) == {}
         and data_figures(_figures("esp32s3", lumilang_data=100, lvgl_data=7)) == {"esp32s3": (100, 7)}),
    ]


def selftest_legacy_objects():
    """Main's figures from before #5443 hold LumiLang objects records: never compared, so none reads as gone."""
    report = build_report((["esp32s3"], [], _figures("esp32s3")), SELF_MAIN, HEAD, BASE, ["esp32s3"], SELF_CAPS)
    return [("main's LumiLang objects rows are left out of what moved", not any(row["metric"] == OBJECTS for row in report["changes"]))]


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


def selftest_wait_artifact():
    """wait_for_artifact: until the artifact appears or its job ends, never for a job that is absent, never past ARTIFACT_WAIT_SECONDS."""
    def failing(path):
        raise OSError("HTTP 502")

    def quiet(call):   # its warnings would be annotations on the CI run that runs this selftest
        with contextlib.redirect_stderr(io.StringIO()):
            return call()

    def waited(appears_after, job_status="in_progress", ends_after=None):
        polls, pauses = [], []

        def api(path):
            if "/artifacts" in path:
                polls.append(path)
                return {"artifacts": [{"name": "sizes-android", "expired": False}] if len(polls) > appears_after else []}
            status = "completed" if ends_after is not None and len(polls) > ends_after else job_status
            return {"jobs": [{"name": "android app (POC)", "status": status}, {"name": "other", "status": "in_progress"}]}
        return wait_for_artifact(api, "o/r", 1, "sizes-android", "android app (POC)", pause=pauses.append), pauses
    return [
        ("an artifact already uploaded is not waited for", waited(0) == (0, [])),
        ("a running job is waited for until its artifact appears", waited(2) == (2 * WAIT_STEP, [WAIT_STEP, WAIT_STEP])),
        ("a job that ended without the artifact ends the wait", waited(99, ends_after=1) == (WAIT_STEP, [WAIT_STEP])),
        ("a skipped or absent job is not waited for", waited(99, job_status="completed") == (0, [])),
        ("the wait ends at ARTIFACT_WAIT_SECONDS", waited(10 ** 6)[0] == ARTIFACT_WAIT_SECONDS),
        ("a failed read is a poll that saw nothing, not an end", quiet(lambda: wait_for_artifact(failing, "o/r", 1, "sizes-android", "android app (POC)", pause=lambda _: None)) == ARTIFACT_WAIT_SECONDS),
    ]


def selftest_comment(report):
    """The comment's cases: its round trip and the one comment per pull request."""
    body = comment_body(report)
    later = body.replace(HEAD, "d" * 40)
    fake = FakeApi([_posted(5, "unrelated")])
    write_comment(fake, "o/r", 7, body)
    write_comment(fake, "o/r", 7, later)
    raced = FakeApi([_posted(9, body), _posted(11, body)])
    write_comment(raced, "o/r", 7, body)
    beside = FakeApi([_posted(3, body, "someone")])
    write_comment(beside, "o/r", 7, later)
    queried = {"author": {"__typename": "Bot", "login": CI_LOGIN}, "body": body}
    others = [_posted(1, later, "someone"), _posted(2, later, CI_LOGIN), {"author": {"__typename": "User", "login": CI_LOGIN}, "body": later},
              {"author": None, "body": later}]
    return [
        ("the comment round-trips", parse_comment(body) == report),
        ("the newest comment of several is read", newest_report([_posted(1, "x"), _posted(2, body), _posted(3, later)])["head"] == "d" * 40),
        ("only CI's comments are size reports, in GraphQL's shape as in REST's", newest_report([queried, *others])["head"] == HEAD
         and newest_report(others) is None),
        ("CI posts its own comment and leaves another account's alone", [method for method, _ in beside.writes] == ["POST", "PATCH"]
         and beside.comments[0]["body"] == body),
        ("one comment per PR, edited in place", [method for method, _ in fake.writes] == ["POST", "PATCH", "PATCH"]
         and len([comment for comment in fake.comments if MARKER_LINE.match(comment["body"])]) == 1 and "d" * 40 in fake.comments[-1]["body"]),
        ("a raced duplicate is deleted, the oldest kept", raced.writes == [("DELETE", "repos/o/r/issues/comments/11"),
                                                                          ("PATCH", "repos/o/r/issues/comments/9")]),
        ("a long comment cuts the smallest parts and says so", _cuts(report)),
        ("not a size report is None", parse_comment("<!-- ciwatch head=x -->") is None),
        ("the visible part is the short table, the full tables sit in a collapsed block", _collapsed(body)),
    ]


def _collapsed(body):
    """Outside <details> only the marker, the one-line head and the moved table: no JSON, no per-part table."""
    visible = body.split("<details>")[0]
    return ("| chip | minimal_flash | LumiLang + LVGL code | whole image |" in visible
            and "| esp32s3 | not measured | 35,459 -> 35,900 B (+441 B) |" in visible
            and "```" not in visible and "| part |" not in visible and body.rstrip().endswith("</details>") and len(visible) < 750)


def selftest_publish():
    """`publish` writes main's figures first and then fails a chip over its cap plus its exceptions: exit 1 with the figures, 0 inside."""
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        (root / "figures").mkdir()
        caps = {"exceptions": [], "chips": {"esp32s3": {"cap": 35500}}}

        def publish(lumilang_engine, exceptions=()):
            (root / "cap.json").write_text(json.dumps({**caps, "exceptions": list(exceptions)}))
            (root / "figures" / "sizes-s3.json").write_text(json.dumps({"measured": ["esp32s3"], "records": _figures("esp32s3", lumilang_engine)}))
            arguments = argparse.Namespace(figures=str(root / "figures"), previous=None, classified_from=None, sha=HEAD, out=str(root / "out.json"),
                                           cap=str(root / "cap.json"))
            with contextlib.redirect_stdout(io.StringIO()) as printed:
                code = command_publish(arguments)
            return code, printed.getvalue(), (root / "out.json").is_file()
        inside, over, excepted = publish(22899), publish(22949), publish(22949, [{"pr": 1, "chips": ["esp32s3"], "bytes": 9, "reason": "a boot loop"}])
    return [
        *selftest_carry(),
        ("main inside its cap publishes and passes, printing the room", inside[0] == 0 and inside[2] and "room 41 B" in inside[1]),
        ("main over its cap fails the run with the figures, after the figures are written", over[0] == 1 and over[2]
         and "::error::size cap: esp32s3: LumiLang + LVGL code 35,509 B is 9 B over its cap of 35,500 B" in over[1]),
        ("...and passes again once a person records the exception", excepted[0] == 0 and "exceptions 9 B" in excepted[1]),
    ]


def selftest_carry():
    """A leg CI-9 skipped is published at this push only when its figure was current at the commit the push was classified from."""
    def published(sizes_file, previous_at, classified_from):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "figures").mkdir()
            (root / "figures" / "sizes-s3.json").write_text(json.dumps(sizes_file))
            (root / "previous.json").write_text(json.dumps({"schema": SCHEMA, "sha": BASE, "at": {"esp32s3": previous_at},
                                                            "records": _figures("esp32s3")}))
            arguments = argparse.Namespace(figures=str(root / "figures"), previous=str(root / "previous.json"), classified_from=classified_from,
                                           sha=HEAD, out=str(root / "out.json"), cap=str(CAP_FILE))
            with contextlib.redirect_stdout(io.StringIO()):
                command_publish(arguments)
            figures = json.loads((root / "out.json").read_text())
            return figures["at"]["esp32s3"], any(row["chip"] == "esp32s3" for row in figures["records"])
    skipped, failed = {"schema": 1, "skipped": "esp32s3"}, {"schema": 1}
    return [
        ("a skipped leg whose figure was current at the commit the push was classified from is published at this push",
         published(skipped, BASE, BASE) == (HEAD, True)),
        ("...not when that figure was itself carried from an older commit", published(skipped, OLDER, BASE) == (OLDER, True)),
        ("...not when the previous figures are of another commit than the one classified from", published(skipped, BASE, OLDER) == (BASE, True)),
        ("...nor without the commit classified from", published(skipped, BASE, None) == (BASE, True)),
        ("a leg that failed keeps its older commit", published(failed, BASE, BASE) == (BASE, True)),
    ]


def _shader(chip, radial):
    return sizerecords.part_records(chip, SHADER, {"pipeline": 9000, "radial": radial})


def selftest_shader():
    """The paint shader's kinds main -> head against a made-up budget (CAP-14)."""
    budget = {"total": {"esp32s3": 11500, "esp32p4": 11500}, "kinds": {"radial": {"budget": {"esp32s3": 2048, "esp32p4": 2048}}}}
    main = {**SELF_MAIN, "records": SELF_MAIN["records"] + _shader("esp32s3", 2000) + _shader("esp32p4", 2000)}
    linked = build_report((["esp32s3"], [], _figures("esp32s3") + _shader("esp32s3", 2300)), main, HEAD, BASE, ["esp32s3"], SELF_CAPS)
    table = shader_table(linked, budget)
    unmeasured = build_report((["esp32s3"], [], _figures("esp32s3")), main, HEAD, BASE, ["esp32s3"], SELF_CAPS)
    unpublished = build_report((["esp32s3"], [], _figures("esp32s3") + _shader("esp32s3", 2300)), SELF_MAIN, HEAD, BASE, ["esp32s3"], SELF_CAPS)
    return [
        ("a kind that moved shows main -> head and its budget, and says how far over it is",
         "| esp32s3 | radial | 2,000 -> 2,300 B (+300 B) | 2,048 B, **252 B over** |" in table),
        ("the shader total shows against the chip's total budget", "| esp32s3 | **total** | 11,000 -> 11,300 B (+300 B) | 11,500 B |" in table),
        ("a kind that did not move is not listed", not any("pipeline" in line for line in table)),
        ("a leg that measured no shader shows no fall to 0", not any(row["metric"] == SHADER for row in unmeasured["changes"])),
        ("a main that published no shader shows no rise from 0", not any(row["metric"] == SHADER for row in unpublished["changes"])),
        ("the comment carries the table", "**Paint shader per kind**" in _body(linked, 0)),
    ]


def _android(text):
    """A made-up APK's records: libpanel2x.so with `text` B of code on arm64-v8a, libpanel.so beside it."""
    rows = [sizerecords.record("android", "apk_file", 9_000_000)]
    for library, code in (("libpanel.so", 1_000_000), ("libpanel2x.so", text)):
        rows += [sizerecords.record("android-arm64-v8a", "library_text", code, part=library),
                 sizerecords.record("android-arm64-v8a", "library_rodata", 200_000, part=library),
                 sizerecords.record("android-arm64-v8a", "library_file", code + 400_000, part=library)]
    return rows


def _android_published(sizes_file, previous, entry="android"):
    """(the `entry` (android, minimal) `publish` writes, its exit code) for one leg file and the previous figures."""
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        (root / "figures").mkdir()
        (root / "figures" / "sizes-android.json").write_text(json.dumps(sizes_file))
        (root / "previous.json").write_text(json.dumps(previous))
        arguments = argparse.Namespace(figures=str(root / "figures"), previous=str(root / "previous.json"), classified_from=None, sha=HEAD,
                                       out=str(root / "out.json"), cap=str(CAP_FILE))
        with contextlib.redirect_stdout(io.StringIO()):
            code = command_publish(arguments)
        return json.loads((root / "out.json").read_text()).get(entry), code


def selftest_android():
    """The Android libraries against main's: what moved shows base -> head; main publishes them, or carries its older ones. @req CAP-7"""
    main = {**SELF_MAIN, "android": {"sha": OLDER, "records": _android(1_000_000)}}
    grown = android_view(_android(1_000_016), main)
    section = "\n".join(android_lines(grown))
    unmoved, first = android_view(_android(1_000_000), main), android_view(_android(1_000_000), SELF_MAIN)
    previous = {"schema": SCHEMA, "sha": BASE, "at": {}, "records": [], "android": {"sha": OLDER, "records": _android(5)}}
    narrow = [{**row, "chip": "android-armeabi-v7a"} for row in _android(900_000) if row["metric"] != "apk_file"]
    both = {**SELF_MAIN, "android": {"sha": OLDER, "records": _android(1_000_000) + narrow}}
    fresh, carried_over = _android_published({"measured": [], "android": _android(7)}, previous), _android_published({"measured": []}, previous)
    return [
        ("a library whose code grew 16 B shows main -> head; its unmoved neighbour does not",
         [(row["part"], row["metric"], row["delta"]) for row in grown["changes"]]
         == [("libpanel2x.so", "library_text", 16), ("libpanel2x.so", "library_file", 16)]),
        ("...in the comment, against main's commit of them, with the APK as a level", "| android-arm64-v8a | library_text | libpanel2x.so | 1,000,000 B | 1,000,016 B | +16 B |"
         in section and f"against main `{OLDER[:8]}`" in section and "APK 9,000,000 B, a level" in section),
        ("nothing moved is one line", "nothing moved against main" in android_lines(unmoved)[1]),
        ("main with no Android figures shows the head's levels", first["at"] is None and "levels" in android_lines(first)[1] and len(first["changes"]) == 6),
        ("a run with no Android figures shows no Android section", android_lines(None) == []),
        ("a library whose .text + .rodata grew 257 B warns in the comment; 256 B and a shrink do not",
         [len(android_view(_android(1_000_000 + delta), main)["warnings"]) for delta in (257, 256, -900)] == [1, 0, 0]
         and "**android-arm64-v8a libpanel2x.so: .text + .rodata grew +257 B, over the 256 B line" in "\n".join(android_lines(android_view(_android(1_000_257), main)))),
        ("an ABI main has and the pull request did not build shows as not built, with no drop to 0",
         not android_view(_android(1_000_000), both)["changes"]
         and "armeabi-v7a: not built on this pull request." in android_lines(android_view(_android(1_000_000), both))),
        ("main publishes this push's Android figures at its commit", fresh == ({"sha": HEAD, "records": sizerecords.order(_android(7))}, 0)),
        ("...and carries the previous ones, with their own commit, when the android job left none", carried_over == (previous["android"], 0)),
    ]


def _minimal(flash, chip="esp32c3"):
    return [sizerecords.record(chip, "minimal_flash", flash), sizerecords.record(chip, "minimal_flash", flash - 1000, part="LumiLang code"),
            sizerecords.record(chip, "minimal_flash", 1000, part="LVGL code"), sizerecords.record(chip, "minimal_ram", 11_853)]


def selftest_minimal():
    """LumiLang-minimal's totals show main -> head on every run that measured them; main publishes them and keeps an unmeasured chip's. @req MEA-22"""
    main = {**SELF_MAIN, "minimal": {"sha": OLDER, "records": _minimal(266_000)}}
    grown, first = minimal_view(_minimal(266_016), main), minimal_view(_minimal(266_016), SELF_MAIN)
    with_ram_part = {**SELF_MAIN, "minimal": {"sha": OLDER, "records": _minimal(266_000) + [sizerecords.record("esp32c3", "minimal_ram", 900, part="LVGL pool peak")]}}
    linked = minimal_view([row for row in _minimal(266_000) if row["metric"] == "minimal_flash"], with_ram_part)
    section = "\n".join(minimal_lines(grown))
    previous = {"schema": SCHEMA, "sha": BASE, "at": {}, "records": [], "minimal": {"sha": OLDER, "records": _minimal(5, "esp32s3")}}
    fresh, carried_over = _android_published({"measured": [], "minimal": _minimal(7)}, previous, "minimal"), _android_published({"measured": []}, previous, "minimal")
    return [
        ("a minimal image 16 B larger shows main -> head on its total, and the unmoved RAM with a 0 change",
         "| esp32c3 | minimal_flash | (total) | 266,000 B | 266,016 B | +16 B |" in section
         and "| esp32c3 | minimal_ram | (total) | 11,853 B | 11,853 B | +0 B |" in section),
        ("...and names the part that moved, never the one that did not", [row["part"] for row in grown["parts"]] == ["LumiLang code"]),
        ("...as report-only, against main's commit of them", "report-only, no gate" in section and f"against main `{OLDER[:8]}`" in section),
        ("a link-only leg's flash records show no RAM row and no RAM part as gone",
         [row["metric"] for row in linked["rows"]] == ["minimal_flash"] and linked["parts"] == []),
        ("main with no minimal figures shows the head's levels", first["at"] is None and "levels" in minimal_lines(first)[1] and "base" not in first["rows"][0]),
        ("a run with no minimal figures shows no section", minimal_lines(None) == []),
        ("main publishes this push's minimal figures and keeps the chip it did not measure",
         fresh[1] == 0 and fresh[0]["sha"] == HEAD and {row["chip"] for row in fresh[0]["records"]} == {"esp32c3", "esp32s3"}),
        ("...and carries the previous ones, with their own commit, when no leg measured any", carried_over == (previous["minimal"], 0)),
        ("the summary table leads with each chip's minimal_flash, main -> head, though no shipped figure moved",
         moved_table({"changes": [], "minimal": grown})[2:] == ["| esp32c3 | 266,000 -> 266,016 B (+16 B) | not built | not built |"]),
        ("...and a level when main has none", moved_table({"changes": [], "minimal": first})[2:] == ["| esp32c3 | 266,016 B (level) | not built | not built |"]),
    ]


def _ratchet_report(changes, lowered=None, base_caps=True, other=False):
    """A report of {chip: change} against caps of 500,000 B, the merged tree's lowered by {chip: bytes}."""
    rows = [{"chip": chip, "main": 450000, "head": 450000 + change, "cap": 500000 - (lowered or {}).get(chip, 0)}
            for chip, change in changes.items()]
    base = {"chips": {chip: {"lumilang_code": 1, "cap": 500000} for chip in changes}, "exceptions": []}
    head = {**base, "chips": {chip: {"lumilang_code": 1, "cap": row["cap"]} for chip, row in zip(changes, rows)},
            **({"note": "edited"} if other else {}), RATCHETS: [{"pr": 7, "lowered": lowered}] if lowered else []}
    return {"cap": rows, **(cap_edit(base, head) if base_caps else {})}


def selftest_ratchet():
    """The saving rule: a chip's LumiLang + LVGL code saving above 256 B takes 40 % of itself, rounded down, off that chip's cap in the same PR."""
    saved = {"esp32s3": -4825, "esp32c3-4mb": -4312, "esp32p4": 30}
    applied = {"esp32s3": 1930, "esp32c3-4mb": 1724}
    return [
        ("a saving of 256 B moves nothing, 257 B lowers by 102 B, 4,825 B by 1,930 B, and a raise by nothing",
         [ratchet_bytes(change) for change in (-256, -257, -4825, 0, 500)] == [0, 102, 1930, 0, 0]),
        ("a saving without the lowering is a problem naming the chip and the bytes",
         [line.split(":")[0] for line in ratchet_check(_ratchet_report(saved))[0]] == ["esp32s3", "esp32c3-4mb"]
         and "1,930 B short" in ratchet_check(_ratchet_report(saved))[0][0]),
        ("...a lowering 1 B short is still one", len(ratchet_check(_ratchet_report(saved, {**applied, "esp32s3": 1929}))[0]) == 1),
        ("with the rule's lowering it passes, and is exact", ratchet_check(_ratchet_report(saved, applied)) == ([], True)),
        ("a lowering past the rule passes the rule but is not exact: the owner's edit", ratchet_check(_ratchet_report(saved, {**applied, "esp32s3": 2000})) == ([], False)),
        ("a raise of a cap, or any other field edited, is never exact", ratchet_check(_ratchet_report(saved, {**applied, "esp32p4": -10}))[1] is False
         and ratchet_check(_ratchet_report(saved, applied, other=True)) == ([], False)),
        ("a raise of code asks nothing of the cap", ratchet_check(_ratchet_report({"esp32s3": 400})) == ([], False)),
        ("a report with no caps at its base names the rerun when a chip needs a lowering, and nothing otherwise",
         "rerun" in ratchet_check(_ratchet_report(saved, base_caps=False))[0][0] and ratchet_check(_ratchet_report({"esp32s3": -256}, base_caps=False)) == ([], False)),
        ("the gate carries the rule's problems into the report", any("esp32s3" in line and "short" in line
                                                                       for line in gate({**_ratchet_report(saved), "not_measured": {}}, [], "")[0])),
        ("a chip's cap added in the merged tree is never the rule's edit", not ratchet_exact({"a": 1930, "new": None}, {"a": 1930}, False)),
        ("a ledger entry rewritten or dropped is another edit", cap_edit({"chips": {}, RATCHETS: [{"pr": 1}]}, {"chips": {}, RATCHETS: []})["cap_other"]
         and not cap_edit({"chips": {}, RATCHETS: [{"pr": 1}]}, {"chips": {}, RATCHETS: [{"pr": 1}, {"pr": 2}]})["cap_other"]),
    ]


def _cap_file(cap, lowered=None, data=137944, exceptions=()):
    """A cap file holding one image: esp32p4-rev3's frozen 381,066 B of LumiLang code and 105,442 B of LVGL code, whose derived cap is 488,940 B."""
    return {"chips": {"esp32p4-rev3": {"lumilang_code": 381066, "lvgl_code": 105442, "data": data, "cap": cap}}, "exceptions": list(exceptions),
            RATCHETS: [{"pr": 50, "lowered": {"esp32p4-rev3": lowered}}] if lowered is not None else []}


def _checked(text):
    """(the exit status of `check-cap` over a file holding `text`, what it said on stderr)."""
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory, "cap.json")
        path.write_text(text)
        with contextlib.redirect_stderr(io.StringIO()) as said, contextlib.redirect_stdout(io.StringIO()):
            return main(["check-cap", "--cap", str(path)]), said.getvalue()


def selftest_check_cap():
    """The cap file's own arithmetic, and the line between a data fault and a check that could not run (CI-53)."""
    unrecorded = cap_problems(_cap_file(499873))
    return [
        ("a cap that is its frozen code plus 0.5 % room adds up", cap_problems(_cap_file(488940)) == []),
        ("a lowering the ledger records comes off it", cap_problems(_cap_file(488000, lowered=940)) == []),
        ("a raise the ledger records is added back to it", cap_problems(_cap_file(489388, lowered=-448)) == []),
        ("a raise the ledger does not record is a problem naming both figures", len(unrecorded) == 1
         and "499,873 B" in unrecorded[0] and "488,940 B" in unrecorded[0]),
        ("a lowering the ledger does not record is a problem too", len(cap_problems(_cap_file(488000))) == 1),
        ("a cap with no data figure beside it is a problem", any("`data`" in problem for problem in cap_problems(_cap_file(488940, data=0)))),
        ("a row missing a figure is a problem, not a crash", cap_problems({"chips": {"esp32s3": {"cap": 1}}})
         == ["esp32s3: its row holds no whole-byte lumilang_code, lvgl_code, data"]),
        ("a file with no chips is a problem", len(cap_problems({"exceptions": []})) == 1),
        ("an exception naming an image the file caps none of is a problem",
         any("caps no image for" in problem for problem in cap_problems(_cap_file(488940, exceptions=[{"pr": 7, "chips": ["esp32zz"], "bytes": 1}])))),
        ("an exception with no whole-byte allowance is a problem, because read_cap would add it to a cap and raise",
         cap_problems(_cap_file(488940, exceptions=[{"pr": 7, "chips": ["esp32p4-rev3"]}])) == [
             "the exception of #7 allows no whole-byte `bytes`, which read_cap adds to each cap it names"]),
        ("check-cap passes a file that adds up", _checked(json.dumps(_cap_file(488940)))[0] == 0),
        ("check-cap fails one that does not, naming the image on stderr, where no redirection of stdout can hide it",
         _checked(json.dumps(_cap_file(499873))) == (1, "::error::flash cap: " + cap_problems(_cap_file(499873))[0] + "\n")),
        ("a cap file that cannot be read is a failure, not a pass: the check did not run", _checked("{not json")[0] == 1
         and "went unchecked" in _checked("{not json")[1]),
    ]


def selftest_no_baseline():
    """No baseline is not a failure (CAP-9). The `size report` job's download of main's figures may leave no file at all - main's own run of the base
    may have failed or expired - and the report then states the absence instead of showing it as no change."""
    saved = os.environ.pop("GITHUB_STEP_SUMMARY", None)
    printed = io.StringIO()
    try:
        with tempfile.TemporaryDirectory() as directory:
            Path(directory, "panel.json").write_text(json.dumps({"measured": ["esp32s3"], "records": _figures("esp32s3")}))
            with contextlib.redirect_stdout(printed):
                code = main(["report", "--figures", directory, "--main", str(Path(directory, "absent.json")), "--head", HEAD, "--base", BASE])
    finally:
        if saved is not None:
            os.environ["GITHUB_STEP_SUMMARY"] = saved
    body = printed.getvalue()
    found = parse_comment(body) or {}
    return [
        ("a report whose baseline file is absent is still written, and the step passes", code == 0 and bool(found)),
        ("...it names no main figures and judges no image against the cap", found.get("figures_at") is None
         and found.get("measured") == [] and found.get("cap") == []),
        ("...it fakes no change column: nothing is compared, and no table reads as nothing moving",
         found.get("changes") == [] and "Nothing was compared" in body and "Nothing moved" not in body),
        ("...the image it measured is unjudged for want of a baseline, an image it did not measure for want of a measurement: not the same reason",
         found.get("not_measured", {}).get("esp32s3") == NO_MAIN_FIGURE and found.get("not_measured", {}).get("esp32p4") == NO_FIGURES),
        ("...and a note says the base was unavailable", any("base unavailable" in note for note in found.get("notes", []))),
    ]


def selftest():
    report, cases = selftest_report()
    cases += selftest_ratchet() + selftest_ratchet_helper()
    cases += selftest_android() + selftest_minimal()
    cases += (selftest_comment(report) + selftest_wait() + selftest_wait_artifact() + selftest_cap() + selftest_critical() + selftest_main_cap() + selftest_data() + selftest_publish()
              + selftest_legacy_objects() + selftest_shader() + selftest_check_cap() + selftest_no_baseline())
    bad = [name for name, ok in cases if not ok]
    for name in bad:   # stderr, and an annotation: CI discards this selftest's stdout, where a failure would exit 1 saying nothing
        print(f"::error::sizereport selftest: BAD {name}", file=sys.stderr)
    print(f"sizereport selftest: {len(cases) - len(bad)}/{len(cases)} ok", file=sys.stderr if bad else sys.stdout)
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
    report.add_argument("--cap", default=str(CAP_FILE))
    report.add_argument("--head", required=True)
    report.add_argument("--base", required=True)
    report.add_argument("--pr", type=int)
    report.add_argument("--comment", action="store_true")
    report.add_argument("--format", choices=("human", "json"), default="human")
    report.add_argument("--absent", default="", help="the sets of the panel legs this pull request's matrix left out: skipped, not missing")
    report.add_argument("--carried", help="the figures of the run whose panel job this head reused (CI-9 Layer B): they stand for the chips it skipped")
    report.add_argument("--carried-from", help="the head that run measured")
    publish = commands.add_parser("publish")
    publish.add_argument("--figures", required=True)
    publish.add_argument("--previous")
    publish.add_argument("--classified-from", help="the main commit CI-9 classified this push from; --previous must be its figures")
    publish.add_argument("--cap", default=str(CAP_FILE))
    publish.add_argument("--sha", required=True)
    publish.add_argument("--out", required=True)
    base_run = commands.add_parser("base-run")
    base_run.add_argument("--sha", required=True)
    base_run.add_argument("--exclude-run")
    wait_artifact = commands.add_parser("wait-artifact")
    wait_artifact.add_argument("--run", required=True)
    wait_artifact.add_argument("--name", required=True)
    wait_artifact.add_argument("--job", required=True)
    check_cap = commands.add_parser("check-cap", help="the flash cap file's own arithmetic (CI-53)")
    check_cap.add_argument("--cap", default=str(CAP_FILE))
    read = commands.add_parser("read")
    read.add_argument("pr", type=int)
    read.add_argument("--format", choices=("human", "json"), default="human")
    ratchet_command = commands.add_parser("ratchet", help="lower the flash cap by the saving rule (DEC-417)")
    ratchet_command.add_argument("--pr", type=int, required=True, help="the pull request whose saving it is")
    source = ratchet_command.add_mutually_exclusive_group(required=True)
    source.add_argument("--from-report", action="store_true", help="the savings of CI's size report for the PR's head")
    source.add_argument("--saving", help="CHIP=BYTES saved,...")
    ratchet_command.add_argument("--base", default="origin/main", help="the ref whose ledger must not list the PR yet")
    ratchet_command.add_argument("--sha", help="the main commit the saving merged as, for the ledger; none while it is not merged")
    ratchet_command.add_argument("--cap", help="a flash cap file other than benchmarks/flash-cap.json")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    return {"report": command_report, "publish": command_publish, "base-run": command_base_run, "wait-artifact": command_wait_artifact,
            "check-cap": command_check_cap, "read": command_read, "ratchet": ratchet_main,
            "selftest": lambda _: selftest()}[arguments.command](arguments)


if __name__ == "__main__":
    sys.exit(main())
