#!/usr/bin/env python3
"""measurecheck - every forced measurement is cheap, and says who reads it. @req MEA-23

A forced measurement is one a rule, gate, skill, brief or CI asks for before ready, merge or an owner decision. Each has an
entry in benchmarks/forced-measurements.yml: its source, tier, when it runs, the rows it may measure (documents x phases x
sizes x chips) and the gate or decision that reads it.

    python3 tools/measurecheck.py check        the ledger against the tier ceilings below, its readers and sources, and
                                                every measuring command in a skill, agent or CI part (under 1 s)
    python3 tools/measurecheck.py guard ENTRY --documents N [--phases N --sizes N --chips N] [--deep REASON]
                                                exit 1 when a run would measure more than ENTRY allows; the measuring
                                                tools call guard() before they start
    python3 tools/measurecheck.py selftest     plants each fault, an over-budget entry and an over-budget run among them

An entry: id; source (file#heading); tier (host, qemu, glass, ci); when (iterate, ready, integration, nightly,
owner-decision); documents (a count or corpus), phases, sizes, chips, per_head; metric; reader (prgate:<row>, cap:<file>,
ci:<step>, skill:<name>, rule:<CLAUDE.md heading> or owner-decision); commands and used_in, the measuring commands it
covers and the files naming them; a CI entry's `step` in .github/ci-checks.yml.

An entry over its tier's ceiling needs `deep: <reason>`; `check` prints it as a Deep line, so it is never silent. A CI
figure step on the gate tier costs at most 60 s (`cost_s` in .github/ci-checks.yml) unless `hold_until` gives a date.
"""
import argparse
import datetime
import fnmatch
import functools
import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
LEDGER = ROOT / "benchmarks" / "forced-measurements.yml"
CI_CHECKS = ROOT / ".github" / "ci-checks.yml"
SCANNED = (".claude/skills/**/*.md", ".claude/agents/**/*.md", ".github/workflows-src/**/*.part")
# A command that measures, flags before the verb allowed; a mention of a tool's other verbs (check, selftest, report) is not one.
VERBS = {"benchset": "profile|bench|replay|variants", "lvbase": "make|compare", "pixelbench": "run", "framebench": "run|host",
         "heaptrace": "run", "lumilangmin": "measure"}
MEASURING = re.compile(r"\b(" + "|".join(VERBS) + r")(?:\.py)?(?:\s+--[\w-]+(?:=\S+)?)*\s+(" + "|".join(VERBS.values()) + r")\b")
TIERS = ("host", "qemu", "glass", "ci")
WHEN = ("iterate", "ready", "integration", "nightly", "owner-decision")
# The most a forced measurement may run per tier and step, without a `deep` reason. "corpus" runs at most once per head.
# Phases are not capped: every phase the touched functions run in can move, and benchset has no phase selector yet.
CEILINGS = {
    ("host", "iterate"): {"documents": 10, "sizes": 1, "chips": 0},
    ("host", "ready"): {"documents": "corpus", "sizes": 1, "chips": 0, "per_head": 1},
    ("host", "integration"): {"documents": "corpus", "sizes": 1, "chips": 0, "per_head": 1},
    ("host", "nightly"): {"documents": "corpus", "sizes": 2, "chips": 0},
    ("host", "owner-decision"): {"documents": 10, "sizes": 2, "chips": 0},
    ("qemu", "iterate"): {"documents": 11, "sizes": 1, "chips": 1},
    ("qemu", "ready"): {"documents": 11, "sizes": 1, "chips": 2, "per_head": 1},
    ("qemu", "owner-decision"): {"documents": 11, "sizes": 1, "chips": 2},
    ("glass", "iterate"): {"documents": 3, "sizes": 1, "chips": 1, "pushes": 1},
    ("glass", "ready"): {"documents": 3, "sizes": 1, "chips": 1, "pushes": 1, "per_head": 1},
    ("glass", "owner-decision"): {"documents": 3, "sizes": 1, "chips": 1, "pushes": 1},
}
CI_GATE_SECONDS = 60
LAB_ONLY_FROM_CI = ("flash", "static-ram")   # these come from CI; a lab build only where CI cannot measure, never as a forced entry
READER = re.compile(r"^(prgate|cap|ci|skill|rule):(.+)$")


def load(path):
    try:
        data = yaml.safe_load(Path(path).read_text())
    except (OSError, yaml.YAMLError) as error:
        raise SystemExit(f"measurecheck: cannot read {path}: {error}") from None
    entries = (data or {}).get("measurements")
    if not entries:
        raise SystemExit(f"measurecheck: {path} lists no measurements")   # an empty ledger is a fault, never a pass (CI-14)
    return entries


def ci_steps(path=CI_CHECKS):
    return {check["step"]: check for check in (yaml.safe_load(Path(path).read_text()) or {}).get("checks", [])}


def reader_exists(reader, root, steps):
    """None when READER names something that exists, else why not."""
    if reader == "owner-decision":
        return None
    match = READER.match(str(reader or ""))
    if not match:
        return f"reader {reader!r} is none of prgate:, cap:, ci:, skill:, rule: or owner-decision"
    kind, target = match.groups()
    if kind == "prgate":
        found = f'("{target}"' in (root / "tools/prgate.py").read_text()
    elif kind == "cap":
        found = (root / target).is_file()
    elif kind == "ci":
        found = target in steps
    elif kind == "skill":
        found = (root / ".claude/skills" / target / "SKILL.md").is_file()
    else:
        found = heading_in(root / "CLAUDE.md", target)
    return None if found else f"reader {reader!r} names nothing that exists"


DATED = re.compile(r"\s+\(\d{4}-\d{2}-\d{2}\)$")


@functools.lru_cache(maxsize=None)
def headings(path):
    """Every heading of PATH, as written and without its trailing (date); empty when PATH is no file."""
    if not path.is_file():
        return frozenset()
    texts = [line.lstrip("#").strip() for line in path.read_text().splitlines() if line.startswith("#")]
    return frozenset(texts) | {DATED.sub("", text) for text in texts}


def heading_in(path, heading):
    return heading in headings(path)


def documents_over(entry, ceiling):
    """The ways ENTRY's document count and runs per head pass CEILING."""
    documents, allowed = entry.get("documents"), ceiling["documents"]
    if documents == "corpus":
        if allowed != "corpus":
            return [f"the whole corpus at {entry['when']} (at most {allowed} documents)"]
        return ["the whole corpus without per_head: 1"] if "per_head" in ceiling and entry.get("per_head") != 1 else []
    if not isinstance(documents, int) or documents < 1:
        return [f"documents {documents!r} is neither a count nor 'corpus'"]
    found = [f"{documents} documents, over the {allowed} the tier allows"] if allowed != "corpus" and documents > allowed else []
    if "per_head" in ceiling and int(entry.get("per_head", 1)) > ceiling["per_head"]:
        found.append(f"{entry.get('per_head')} runs per head, over the {ceiling['per_head']} the tier allows")
    return found


def over_ceiling(entry):
    """The ways ENTRY's rows pass its tier's ceiling, empty when inside it."""
    ceiling = CEILINGS.get((entry.get("tier"), entry.get("when")))
    if ceiling is None:
        return [f"no ceiling for tier {entry.get('tier')!r} at {entry.get('when')!r}"]
    return documents_over(entry, ceiling) + [f"{entry.get(field)} {field}, over the {ceiling[field]} the tier allows"
                                             for field in ("sizes", "chips", "pushes")
                                             if field in ceiling and int(entry.get(field, 0)) > ceiling[field]]


def source_faults(entry, root):
    source, _, heading = str(entry.get("source", "")).partition("#")
    if not source or not (root / source).is_file():
        return [f"source {entry.get('source')!r} is not a file"]
    return [f"source heading {heading!r} is not in {source}"] if heading and not heading_in(root / source, heading) else []


def reader_faults(entry, root, steps, held):
    if entry.get("reader") is None:
        return [] if held else ["no reader: a figure no gate, cap or decision reads runs nightly or goes"]
    if entry["reader"] == f"ci:{entry.get('step')}":
        return ["a CI step is not its own reader: name the cap, prgate row or decision that reads it"]
    why = reader_exists(entry["reader"], root, steps)
    return [why] if why else []


def ci_faults(entry, steps, held):
    step = steps.get(entry.get("step"))
    if step is None:
        return [f"step {entry.get('step')!r} is not in .github/ci-checks.yml"]
    if step.get("tier") == "gate" and int(step.get("cost_s", 0)) > CI_GATE_SECONDS and not held:
        return [f"a {step['cost_s']} s figure step on the gate tier, over {CI_GATE_SECONDS} s"]
    return []


def measured_faults(entry):
    found = [f"{entry['metric']} comes from CI's size report and census, never from a {entry['tier']} run"] \
        if entry.get("metric") in LAB_ONLY_FROM_CI else []
    return found + ([] if entry.get("deep") else over_ceiling(entry))


def check_entry(entry, root, steps, today):
    hold = entry.get("hold_until")
    held = isinstance(hold, datetime.date) and hold >= today
    problems = source_faults(entry, root)
    problems += [f"tier {entry.get('tier')!r} is none of {TIERS}"] if entry.get("tier") not in TIERS else []
    problems += [f"when {entry.get('when')!r} is none of {WHEN}"] if entry.get("when") not in WHEN else []
    problems += [f"hold_until {hold} has passed, or is no date"] if hold is not None and not held else []
    problems += reader_faults(entry, root, steps, held)
    problems += ci_faults(entry, steps, held) if entry.get("tier") == "ci" else measured_faults(entry)
    return [f"{entry.get('id', '?')}: {problem}" for problem in problems]


def scan_commands(root):
    """Every (file, command) a skill, agent or CI part names."""
    found = set()
    for pattern in SCANNED:
        for path in sorted(root.glob(pattern)):
            for match in MEASURING.finditer(path.read_text(errors="replace")):
                tool, verb = match.groups()
                if re.fullmatch(VERBS[tool], verb):
                    found.add((str(path.relative_to(root)), f"{tool} {verb}"))
    return found


def check_commands(entries, root):
    problems, used = [], set()
    for path, command in sorted(scan_commands(root)):
        owners = [entry for entry in entries if command in entry.get("commands", [])
                  and any(fnmatch.fnmatch(path, glob) for glob in entry.get("used_in", []))]
        if not owners:
            problems.append(f"{path} runs `{command}` and no entry lists it (commands + used_in)")
        used.update((entry["id"], command, glob) for entry in owners for glob in entry["used_in"] if fnmatch.fnmatch(path, glob))
    for entry in entries:
        for glob in entry.get("used_in", []):
            for command in entry.get("commands", []):
                if (entry.get("id"), command, glob) not in used:
                    problems.append(f"{entry.get('id')}: `{command}` in {glob} is listed but no longer there")
    return problems


def check(ledger=LEDGER, root=ROOT, today=None):
    """(problems, deep lines, entry count) of the ledger at LEDGER over the tree ROOT."""
    today = today or datetime.date.today()
    entries = load(ledger)
    steps = ci_steps(root / ".github" / "ci-checks.yml")
    problems = []
    seen = set()
    for entry in entries:
        if entry.get("id") in seen:
            problems.append(f"{entry.get('id')}: listed twice")
        seen.add(entry.get("id"))
        problems += check_entry(entry, root, steps, today)
    problems += check_commands(entries, root)
    deep = [f"Deep: {entry['id']}, {entry['deep']}" for entry in entries if entry.get("deep")]
    return problems, deep, len(entries)


def guard(entry_id, documents, phases=1, sizes=1, chips=0, deep=None, ledger=LEDGER):
    """None when a run of DOCUMENTS x PHASES x SIZES x CHIPS fits ENTRY_ID, a `Deep:` line when DEEP lets it past, else
    raises SystemExit naming the cap. The measuring tools call this before they measure anything."""
    entry = next((entry for entry in load(ledger) if entry.get("id") == entry_id), None)
    if entry is None or "documents" not in entry:
        raise SystemExit(f"measurecheck: no entry {entry_id!r} with a documents cap in {ledger}")
    limit = entry.get("documents")
    over = []
    if limit != "corpus" and documents > limit:
        over.append(f"{documents} documents, over {limit}")
    for field, value in (("phases", phases), ("sizes", sizes), ("chips", chips)):
        if field in entry and value > int(entry[field]):
            over.append(f"{value} {field}, over {entry[field]}")
    if not over:
        return None
    if deep:
        line = f"Deep: {entry_id}, {deep}, {'; '.join(over)}"
        print(line + "  (name it in the PR body)", file=sys.stderr)
        return line
    raise SystemExit(f"This run measures {'; '.join(over)}, more than its cap allows. "
                     "Measure only what the change moves, or give a reason with --deep.")


def command_check(_options):
    problems, deep, count = check()
    for line in deep:
        print(line)
    for problem in problems:
        print(f"::error::measurecheck: {problem}")
    print(f"measurecheck: {count} forced measurements, {len(problems)} problems, {len(deep)} deep")
    return 1 if problems else 0


def command_guard(options):
    guard(options.entry, options.documents, options.phases, options.sizes, options.chips, options.deep)
    return 0


PLANTED = {"id": "planted", "source": "CLAUDE.md", "tier": "host", "when": "iterate", "documents": 10, "phases": 6,
           "sizes": 1, "metric": "ir", "reader": "owner-decision"}


def caught(problems, text):
    return any(text in problem for problem in problems)


def refusal_of(call):
    """The SystemExit text CALL raises, or '' when it returns."""
    try:
        call()
    except SystemExit as refusal:
        return str(refusal)
    return ""


def selftest_entries(expect):
    steps = {"logic/A figure": {"step": "logic/A figure", "cost_s": 115, "tier": "gate"}}

    def faults(**change):
        return check_entry({**PLANTED, **change}, ROOT, steps, datetime.date(2026, 12, 9))

    ci_entry = {"tier": "ci", "step": "logic/A figure", "reader": "owner-decision"}
    expect("a planted entry inside its ceiling passes", faults() == [])
    expect("40 documents while iterating are over budget", caught(faults(documents=40), "over the 10"))
    expect("both sizes while iterating are over budget", caught(faults(sizes=2), "sizes"))
    expect("the corpus while iterating is over budget", caught(faults(documents="corpus"), "whole corpus"))
    expect("the corpus twice per head is refused", caught(faults(when="ready", documents="corpus", per_head=2), "per_head"))
    expect("a QEMU set three times per head is refused",
           caught(faults(tier="qemu", when="ready", documents=11, chips=2, per_head=3), "runs per head"))
    expect("a deep reason lets an entry past and only then", faults(documents=40, deep="CAP-1 boot") == [])
    expect("a missing reader is refused", caught(faults(reader=None), "no reader"))
    expect("a reader that names nothing is refused", caught(faults(reader="cap:benchmarks/nope.json"), "names nothing"))
    expect("a reader heading must be whole", caught(faults(reader="rule:Internal"), "names nothing"))
    expect("a lab flash figure is refused", caught(faults(metric="flash"), "never from"))
    expect("a 115 s CI figure step on the gate tier is refused", caught(faults(**ci_entry), "over 60 s"))
    expect("a CI step that reads itself is refused", caught(faults(**{**ci_entry, "reader": "ci:logic/A figure"}), "own reader"))
    expect("a dated hold lets it run until its date", faults(**ci_entry, hold_until=datetime.date(2027, 1, 1)) == [])
    expect("an expired hold is refused", caught(faults(**ci_entry, hold_until=datetime.date(2026, 1, 1)), "has passed"))


def selftest_commands(expect, root):
    skill = root / ".claude/skills/demo/SKILL.md"
    skill.parent.mkdir(parents=True)
    skill.write_text("Run `python3 tools/lvbase.py compare SHA HEAD` and `heaptrace.py report`.\n")
    expect("an unlisted measuring command in a skill is caught",
           check_commands([], root) == [".claude/skills/demo/SKILL.md runs `lvbase compare` and no entry lists it (commands + used_in)"])
    nested = root / ".claude/skills/demo/ref/deep.md"
    nested.parent.mkdir()
    nested.write_text("`benchset.py --no-cache profile --only a,b`\n")
    expect("flags before the verb and a nested file are seen", (".claude/skills/demo/ref/deep.md", "benchset profile") in scan_commands(root))
    nested.unlink()
    listed = [{"id": "band", "commands": ["lvbase compare"], "used_in": [".claude/skills/*/SKILL.md"]}]
    expect("a listed one passes", check_commands(listed, root) == [])
    listed[0]["commands"].append("pixelbench run")
    expect("a listed command no longer used is caught", caught(check_commands(listed, root), "no longer there"))


def selftest_guard(expect, root):
    ledger = root / "ledger.yml"
    ledger.write_text(yaml.safe_dump({"measurements": [{**PLANTED, "id": "affected"}]}))
    expect("a planted 25-document run is refused", "25 documents, over 10" in refusal_of(lambda: guard("affected", 25, ledger=ledger)))
    expect("a 10-document run passes", guard("affected", 10, ledger=ledger) is None)
    expect("--deep runs it and returns the Deep line",
           (guard("affected", 25, deep="corpus check", ledger=ledger) or "").startswith("Deep: affected"))
    ledger.write_text("measurements: []\n")
    expect("an empty ledger fails", refusal_of(lambda: load(ledger)) != "")


def selftest(_options=None):
    import tempfile
    failures = []

    def expect(label, condition):
        print(("ok    " if condition else "FAIL  ") + label)
        if not condition:
            failures.append(label)

    selftest_entries(expect)
    with tempfile.TemporaryDirectory() as directory:
        selftest_commands(expect, Path(directory))
        selftest_guard(expect, Path(directory))
    print(f"measurecheck selftest: {len(failures)} failed")
    return 1 if failures else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check")
    commands.add_parser("selftest")
    guarded = commands.add_parser("guard")
    guarded.add_argument("entry")
    guarded.add_argument("--documents", type=int, required=True)
    guarded.add_argument("--phases", type=int, default=1)
    guarded.add_argument("--sizes", type=int, default=1)
    guarded.add_argument("--chips", type=int, default=0)
    guarded.add_argument("--deep", metavar="REASON")
    options = parser.parse_args(argv)
    return {"check": command_check, "guard": command_guard, "selftest": selftest}[options.command](options)


if __name__ == "__main__":
    sys.exit(main())
