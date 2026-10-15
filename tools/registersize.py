#!/usr/bin/env python3
"""registersize - the register's entries, held to a size budget that may only go down.

    python3 tools/registersize.py check         against tools/registersize-baseline.json
    python3 tools/registersize.py top [N]       the largest breaches, ranked
    python3 tools/registersize.py record        lower the baseline to the tree (never raises it)
    python3 tools/registersize.py record --approve ID --why "<decision, date, issue link>"
                                                the one way a baseline grows (a reviewed diff)
    python3 tools/registersize.py selftest      prove each rule can fire

Budget, in words (`len(text.split())`, as `wc -w`): `need` 150, each `accepts`
line 60, `note` 150; and the whole entry (need, accepts and note together) 800
words and 16 accepts lines, because the sections can each pass and the entry
still be huge. What belongs in an entry is requirements/CLAUDE.md; this
only counts. Obsolete entries are not judged.

A ratchet in the shape of commentcheck.py, kept per entry. An entry over budget
sits in the baseline with its breach sizes and a hash of its prose. `check` fails when
  - an entry not in the baseline breaches (a new entry, or one that grew);
  - a baselined entry's prose changed and it is still over budget: touch it, and
    it comes within budget;
  - a baselined entry is now within budget, or gone, or obsolete: run `record`,
    so the number only goes down;
  - the budget in the baseline is not the one in this file.
An approved entry (a genuine compound check, with its reason and link in the
baseline) may be edited but never grow past the sizes recorded when it was approved.
`check` also WARNS, never fails, on an `accepts` line that reads as a measured
before/after figure: the limit stays in the register, the evidence goes to the
benchmark, the test or the PR. The figure test is a regex and misses some.

Cost: reads the register and its prose once, about 1 s; no git, no network. @req REG-13
"""
import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import reqtrace  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools" / "registersize-baseline.json"
BUDGET = {"need": 150, "accepts": 60, "note": 150, "total": 800, "lines": 16}
WARNINGS_PRINTED = 12   # figure-carrying lines `check` prints; `top --figures` prints all

UNIT = r"(?:ms|µs|us|s|KB|kB|MB|B|bytes|instructions|Ir|%|x|×)"
FIGURE = re.compile(rf"\b\d[\d,.]*\s?{UNIT}\b.*\b(?:before|was|measured|on main|from)\b"
                    rf"|\b(?:before|was|measured)\b.*\b\d[\d,.]*\s?{UNIT}\b")


def words(text):
    return len(text.split())


def entry_parts(entry):
    """(need, accepts lines, note) of `entry` as text."""
    lines = entry.get("accepts") or []
    lines = [lines] if isinstance(lines, str) else [str(line) for line in lines]
    return entry.get("need") or "", lines, entry.get("note") or ""


def section_breaches(need, lines, note):
    """The per-section overruns: {"need": n, "accepts": [n, ...], "note": n}."""
    over = {}
    if words(need) > BUDGET["need"]:
        over["need"] = words(need)
    long_lines = sorted((words(line) for line in lines if words(line) > BUDGET["accepts"]), reverse=True)
    if long_lines:
        over["accepts"] = long_lines
    if words(note) > BUDGET["note"]:
        over["note"] = words(note)
    return over


def entry_breaches(need, lines, note):
    """The whole-entry overruns: {"total": words, "lines": count}."""
    over = {}
    total = words(need) + words(note) + sum(words(line) for line in lines)
    if total > BUDGET["total"]:
        over["total"] = total
    if len(lines) > BUDGET["lines"]:
        over["lines"] = len(lines)
    return over


def breaches(entry):
    """What of `entry` is over budget, {"need": n, ..., "hash": h}, and its figure lines."""
    need, lines, note = entry_parts(entry)
    over = dict(section_breaches(need, lines, note), **entry_breaches(need, lines, note))
    if over:
        over["hash"] = hashlib.sha1(json.dumps([need, lines, note]).encode()).hexdigest()[:10]
    return over, [(entry["id"], words(line), line) for line in lines if FIGURE.search(line)]


def measure(entries):
    """({id: breaches}, [figure-carrying accepts lines]) over the live entries; obsolete ones are not judged."""
    over, figures = {}, []
    for entry in entries:
        if entry.get("status") == "obsolete":
            continue
        found, figure_lines = breaches(entry)
        figures += figure_lines
        if found:
            over[entry["id"]] = found
    return over, figures


def within(now, cap):
    """Is the measured breach `now` no bigger than the recorded `cap`, section by section, line by line?"""
    for section in ("need", "note", "total", "lines"):
        if now.get(section, 0) > cap.get(section, 0):
            return False
    lines_now, lines_cap = now.get("accepts", []), cap.get("accepts", [])
    return len(lines_now) <= len(lines_cap) and all(x <= y for x, y in zip(lines_now, lines_cap))


def judge(over, baseline):
    """The failures of `over` (measure) against the loaded baseline, as sentences."""
    out = []
    if baseline.get("budget") != BUDGET:
        out.append(f"the baseline records budget {baseline.get('budget')}, this file says {BUDGET}: "
                   "a budget change is a reviewed edit of both")
    recorded = baseline.get("entries", {})
    for entry_id, now in sorted(over.items()):
        was = recorded.get(entry_id)
        if was is None:
            out.append(f"{entry_id}: over budget and not baselined ({describe(now)}); shorten it - "
                       "requirements/CLAUDE.md says what belongs")
        elif "approved" in was:
            if not within(now, was):
                out.append(f"{entry_id}: approved at {describe(was)}, now {describe(now)}; an approval does not grow")
        elif now["hash"] != was["hash"]:
            out.append(f"{entry_id}: edited while over budget ({describe(now)}); a touched entry comes within budget")
    for entry_id in sorted(recorded):
        if entry_id not in over:
            out.append(f"{entry_id}: baselined, but now within budget, obsolete or gone; run "
                       "`python3 tools/registersize.py record` to lower the baseline")
    return out


def describe(over):
    parts = []
    if "need" in over:
        parts.append(f"need {over['need']}/{BUDGET['need']}")
    if "accepts" in over:
        parts.append(f"{len(over['accepts'])} accepts line(s), longest {over['accepts'][0]}/{BUDGET['accepts']}")
    if "note" in over:
        parts.append(f"note {over['note']}/{BUDGET['note']}")
    if "total" in over:
        parts.append(f"entry {over['total']}/{BUDGET['total']} words")
    if "lines" in over:
        parts.append(f"{over['lines']}/{BUDGET['lines']} accepts lines")
    return ", ".join(parts)


def load_baseline():
    if not BASELINE.is_file():
        return None
    return json.loads(BASELINE.read_text())


def dump(baseline):
    """One entry per line, so two branches lowering different entries merge."""
    lines = [f' "budget": {json.dumps(baseline["budget"])},', ' "entries": {']
    items = sorted(baseline["entries"].items())
    for position, (entry_id, over) in enumerate(items):
        lines.append(f'  {json.dumps(entry_id)}: {json.dumps(over)}{"," if position + 1 < len(items) else ""}')
    return "{\n" + "\n".join(lines) + "\n }\n}\n"


def run_check(_args):
    baseline = load_baseline()
    if baseline is None:
        print("no tools/registersize-baseline.json; `record` writes one", file=sys.stderr)
        return 2
    entries = reqtrace.load_register()
    over, figures = measure(entries)
    live = sum(1 for entry in entries if entry.get("status") != "obsolete")
    failures = judge(over, baseline)
    for failure in failures:
        print("FAIL", failure)
    if figures:
        print(f"warn: {len(figures)} accepts line(s) read as measured before/after figures "
              "(evidence belongs in the benchmark, test or PR; the limit stays):")
        for entry_id, count, text in figures[:WARNINGS_PRINTED]:
            print(f"  {entry_id} ({count} words) {text[:90]}")
        if len(figures) > WARNINGS_PRINTED:
            print(f"  ... {len(figures) - WARNINGS_PRINTED} more: `python3 tools/registersize.py top --figures`")
    print(f"registersize: {live - len(over)} of {live} live entries within budget, "
          f"{len(over)} over ({len(baseline['entries'])} baselined); "
          f"budget need {BUDGET['need']} / accepts line {BUDGET['accepts']} / note {BUDGET['note']} words, "
          f"entry {BUDGET['total']} words / {BUDGET['lines']} accepts lines")
    return 1 if failures else 0


def run_top(args):
    over, figures = measure(reqtrace.load_register())
    if args.figures:
        for entry_id, count, text in sorted(figures):
            print(f"{entry_id:<8}{count:>5}  {text[:110]}")
        return 0
    rows = []
    for entry_id, found in over.items():
        rows += [(found.get("need", 0), entry_id, "need"), (found.get("note", 0), entry_id, "note"),
                 (found.get("total", 0), entry_id, "entry")]
        rows += [(count, entry_id, "accepts") for count in found.get("accepts", [])]
    for count, entry_id, section in sorted((row for row in rows if row[0]), reverse=True)[:args.n]:
        print(f"{count:>6}  {entry_id:<8}{section}")
    return 0


def adopted(baseline, over):
    """Entries over only the whole-entry cap, seeded once when the baseline predates the cap."""
    if "total" in baseline.get("budget", {}):
        return {}
    return {entry_id: dict(found) for entry_id, found in over.items()
            if entry_id not in baseline["entries"] and ("total" in found or "lines" in found)}


def approval(args, over):
    """({id: breaches + reason}, error) for `record --approve`."""
    if not args.approve:
        return {}, None
    if args.approve not in over:
        return {}, f"{args.approve} is not over budget; nothing to approve"
    if not args.why or not re.search(r"\d{4}-\d{2}-\d{2}", args.why) or not re.search(r"#\d+|https?://", args.why):
        return {}, "--why needs a date (YYYY-MM-DD) and an issue or PR link"
    return {args.approve: dict(over[args.approve], approved=args.why)}, None


def lower(recorded, over):
    """Turn the ratchet on `recorded` in place; the ids edited while still over budget."""
    refused = []
    for entry_id in list(recorded):
        was = recorded[entry_id]
        if entry_id not in over:
            del recorded[entry_id]           # fell within budget, obsolete or gone: the ratchet turns
        elif "approved" in was:
            if within(over[entry_id], was):
                recorded[entry_id] = dict(over[entry_id], approved=was["approved"])
        elif over[entry_id]["hash"] != was["hash"]:
            refused.append(entry_id)         # edited and still over: shorten it
    return refused


def run_record(args):
    over, _ = measure(reqtrace.load_register())
    baseline = load_baseline()
    added = {}
    if baseline is None:
        baseline, added = {"budget": BUDGET, "entries": {}}, dict(over)
    else:
        added = adopted(baseline, over)
        baseline["budget"] = BUDGET
    approved, error = approval(args, over)
    if error:
        print(error, file=sys.stderr)
        return 1
    added.update(approved)
    recorded = baseline["entries"]
    refused = lower(recorded, over)
    recorded.update(added)
    refused += [entry_id for entry_id in over if entry_id not in recorded]
    if refused:
        print("record never raises the baseline; over budget and not baselined:", ", ".join(sorted(set(refused))),
              file=sys.stderr)
        print("shorten them, or `record --approve ID --why \"...\"` for a genuine compound check", file=sys.stderr)
        return 1
    BASELINE.write_text(dump(baseline))
    print(f"wrote {BASELINE.relative_to(ROOT)}: {len(recorded)} entries")
    return 0


def sample(entry_id, need="x", accepts=("x",), note="", status="done"):
    return {"id": entry_id, "status": status, "need": need, "accepts": list(accepts), "note": note}


def run_selftest(_args):
    failed = []

    def check(ok, what):
        print(("ok   " if ok else "FAIL ") + what)
        if not ok:
            failed.append(what)

    empty = {"budget": BUDGET, "entries": {}}
    long_text = "w " * 200
    long_line = "w " * 70
    over, _ = measure([sample("A-1")])
    check(judge(over, empty) == [], "a short entry passes")
    over, _ = measure([sample("A-1", need=long_text)])
    check(len(judge(over, empty)) == 1, "a new over-long need fails")
    over, _ = measure([sample("A-1", accepts=["ok", long_line])])
    check("accepts" in over["A-1"] and len(judge(over, empty)) == 1, "a new over-long accepts line fails")
    over, _ = measure([sample("A-1", note=long_text)])
    baseline = {"budget": BUDGET, "entries": {"A-1": dict(over["A-1"])}}
    check(judge(over, baseline) == [], "an unchanged baselined entry passes")
    edited, _ = measure([sample("A-1", note=long_text + "more")])
    check(len(judge(edited, baseline)) == 1, "a baselined entry edited and still over fails")
    shortened, _ = measure([sample("A-1", note="short")])
    check(len(judge(shortened, baseline)) == 1, "a baselined entry now within budget asks for record")
    check(len(judge({}, baseline)) == 1, "a baselined entry that is gone asks for record")
    obsolete, _ = measure([sample("A-1", note=long_text, status="obsolete")])
    check(obsolete == {}, "an obsolete entry is not judged")
    approved = {"budget": BUDGET, "entries": {"A-1": dict(over["A-1"], approved="2026-10-15 owner/repo#1")}}
    smaller, _ = measure([sample("A-1", note="w " * 190)])
    check(judge(smaller, approved) == [], "an approved entry may be edited below its recorded size")
    bigger, _ = measure([sample("A-1", note="w " * 260)])
    check(len(judge(bigger, approved)) == 1, "an approved entry may not grow")
    check(len(judge({}, {"budget": {"need": 1}, "entries": {}})) == 1, "a different budget fails")
    many, _ = measure([sample("A-1", accepts=["w"] * 17)])
    check("lines" in many["A-1"] and len(judge(many, empty)) == 1, "a new entry of 17 accepts lines fails")
    huge, _ = measure([sample("A-1", need="w " * 150, accepts=["w " * 55] * 10, note="w " * 150)])
    check("total" in huge["A-1"] and "need" not in huge["A-1"] and len(judge(huge, empty)) == 1,
          "sections within budget but the entry over 800 words fails")
    _, figures = measure([sample("A-1", accepts=["boot took 4.2 s before the change"])])
    check(len(figures) == 1 and judge({}, empty) == [], "a figure line is a warning only")
    _, figures = measure([sample("A-1", accepts=["a press costs at most 1.2x LVGL's own search"])])
    check(figures == [], "a limit with its check is not a figure")
    return 1 if failed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawTextHelpFormatter,
                                     epilog="Budget: need 150, accepts line 60, note 150 words; entry 800 words, 16 accepts lines. See requirements/CLAUDE.md.")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check", help="fail on a new breach, a touched entry still over, or a stale baseline")
    top = commands.add_parser("top", help="the largest breaches")
    top.add_argument("n", nargs="?", type=int, default=20)
    top.add_argument("--figures", action="store_true", help="list accepts lines that read as before/after figures")
    record = commands.add_parser("record", help="lower the baseline to the tree; never raises it")
    record.add_argument("--approve", metavar="ID", help="admit one over-budget entry at its current size")
    record.add_argument("--why", help="the decision: a date and an issue or PR link")
    commands.add_parser("selftest", help="prove each rule fires")
    args = parser.parse_args(argv)
    return {"check": run_check, "top": run_top, "record": run_record, "selftest": run_selftest}[args.command](args)


if __name__ == "__main__":
    sys.exit(main())
