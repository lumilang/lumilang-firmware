#!/usr/bin/env python3
"""@req WEB-99. What the probe can test against what the corpus asks of it, and the capability contract that names the tests.

    python3 tools/probecoverage.py check    fail on a corpus board whose display bus or touch controller the probe cannot test, unless
                                            probe/coverage_gaps.yml names it with an open issue, on an entry nothing needs any more
                                            (the ratchet: delete it when its driver lands), and on a probe/CAPABILITIES.md row that
                                            names a missing test, an unknown requirement or no issue
    python3 tools/probecoverage.py gaps     each gap with the boards it holds back

A touch family is testable when probe/main/touch.c's driven_controller reaches it (I2C) or the file names it (SPI); a display is
testable when probeparity says the probe draws its bus and controller on its chip. A controller board_io names no driver for is the
panel's gap (HW-64), not this check's. Reading code and the committed corpus only: nothing here ran on glass. Needs cc, PyYAML.
"""
import argparse
import re
import sys
from collections import defaultdict
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import hwsupport  # noqa: E402
import probeparity  # noqa: E402

GAPS = ROOT / "probe/coverage_gaps.yml"
CONTRACT = ROOT / "probe/CAPABILITIES.md"
TOUCH_SOURCE = ROOT / "probe/main/touch.c"
LINKED_FROM = ("tools/PAGE-SPEC.md", "CLAUDE.md", "probe/CLAUDE.md")
STATUSES = ("covered", "partly", "gap")
TIERS = ("host sim", "page harness", "e2e", "QEMU", "glass")
ISSUE = r"display-fleet#\d+"


def called_bodies(source, function):
    """The text of a static function and, one level down, of every static function of the file it calls."""
    found = re.search(rf"static\s+\w+\s+{function}\s*\([^)]*\)\s*\{{(.*?)\n\}}", source, re.S)
    if not found:
        sys.exit(f"probecoverage: {function} is not in probe/main/touch.c: update tools/probecoverage.py with the new shape")
    text = found.group(0)
    for name in set(re.findall(r"\b(\w+)\s*\(", found.group(1))):
        helper = re.search(rf"static\s+\w+\s+{name}\s*\([^)]*\)[^;{{]*\{{(.*?)\}}", source, re.S)
        text += helper.group(0) if helper and name != function else ""
    return text


def testable_touch(source, families):
    """The touch families the probe's test reaches: the kinds driven_controller names (I2C) and the SPI parts touch.c names, as a string or as board_io's kind."""
    reached = called_bodies(source, "driven_controller")
    kinds = set(re.findall(r"BOARD_IO_TOUCH_(\w+)", reached))
    every_i2c = "board_io_touch_is_i2c" in reached   # board_io's own predicate: each I2C family, none named here
    return {each["family"] for each in families if (every_i2c or each["family"].upper() in kinds if not each["spi"] else f'"{each["family"]}"' in source or f"BOARD_IO_TOUCH_{each['family'].upper()}" in source)}


def touch_findings(support, boards, source):
    """{touch:FAMILY: [board]}: boards whose touch family board_io names and the probe's test cannot reach."""
    families = support.manifest["touch"]["families"]
    reached = testable_touch(source, families)
    found = defaultdict(list)
    for ident, board, entry in boards:
        touch = (board or entry or {}).get("touch")
        name = hwsupport.controller_text(touch.get("controller")) if isinstance(touch, dict) else ""
        family = support.oracle.touch_family(name.split(" / ")[0])[0] if name else None
        if family and family not in reached:
            found[f"touch:{family}"].append(ident)
    return found


def display_findings(support, gate, rows=None):
    """{display:BUS@CHIP: [board]}: boards the panel draws on, whose bus and controller the probe does not."""
    drivers = {each["family"]: each for each in (rows if rows is not None else support.manifest["display"]["rows"])}
    found = defaultdict(list)
    for ident, result in sorted(support.results.items()):
        if result["verdict"] != "supported":
            continue
        bus, chip, name = result["bus"], result["chip"], result["controller"]
        family = support.oracle.panel_and_touch(name)[0] if name else "unknown"
        draws, _ = probeparity.probe_verdict(chip, bus, name, drivers.get(family if name else probeparity.GUESS.get(bus)), gate)
        if not draws:
            found[f"display:{bus}@{chip}"].append(ident)
    return found


def judge_gaps(found, allowed):
    """[problem]: a finding no entry names, an entry nothing needs, an entry with no issue."""
    problems = [f"{key}: {len(boards)} boards the probe cannot test and no entry in probe/coverage_gaps.yml names it: {', '.join(boards[:6])}{' ...' if len(boards) > 6 else ''}"
                for key, boards in sorted(found.items()) if key not in {each["key"] for each in allowed}]
    for each in allowed:
        if each["key"] not in found:
            problems.append(f"{each['key']} is in probe/coverage_gaps.yml and the probe tests it now: delete the entry")
        if not re.fullmatch(ISSUE, str(each.get("issue", ""))):
            problems.append(f"{each['key']} names no LumiLang issue")
    return problems


def contract_rows(text):
    """[{id, assertion, reqs, tests, tier, status, open}] of the contract's table rows."""
    rows = []
    for line in text.splitlines():
        cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
        if len(cells) == 7 and re.fullmatch(r"INS-\d+", cells[0]):
            rows.append({"id": cells[0], "assertion": cells[1], "reqs": re.findall(r"[A-Z]+-\d+", cells[2]),
                         "tests": re.findall(r"`([^`]+)`", cells[3]), "tier": cells[4], "status": cells[5], "open": re.findall(ISSUE, cells[6])})
    return rows


def judge_row(row, register_ids, listed, root=ROOT):
    """[problem] of one contract row: its status, tier, requirements, tests and issues each point at something real."""
    name = row["id"]
    problems = []
    if row["status"] not in STATUSES:
        problems.append(f"{name}: status {row['status']!r} is none of {', '.join(STATUSES)}")
    if not all(each.strip() in TIERS for each in row["tier"].split(",")):
        problems.append(f"{name}: tier {row['tier']!r} is not from {', '.join(TIERS)}")
    problems += [f"{name}: requirement {each} is not in the register" for each in row["reqs"] if each not in register_ids]
    problems += [f"{name}: test {each.split()[0]} does not exist" for each in row["tests"] if not (root / each.split()[0]).exists()]
    for missing, said in ((not row["reqs"], "no requirement"), (row["status"] != "gap" and not row["tests"], f"{row['status']} with no test"),
                          (row["status"] != "covered" and not row["open"], f"{row['status']} with no open issue")):
        problems += [f"{name}: {said}"] if missing else []
    return problems + [f"{name}: {each} has no line in the open-items list" for each in row["open"] if each not in listed]


def judge_contract(text, register_ids, root=ROOT):
    rows = contract_rows(text)
    listed = set(re.findall(rf"^- ({ISSUE}) ", text, re.M))
    return ([] if rows else ["probe/CAPABILITIES.md holds no INS- row"]) + [problem for row in rows for problem in judge_row(row, register_ids, listed, root)]


def links_missing(root=ROOT):
    return [f"{path} does not link probe/CAPABILITIES.md" for path in LINKED_FROM if "CAPABILITIES.md" not in (root / path).read_text()]


def gather():
    support = hwsupport.support()
    boards = hwsupport.load_boards()
    gate = probeparity.probe_gate()
    found = {**touch_findings(support, boards, TOUCH_SOURCE.read_text()), **display_findings(support, gate)}
    return found, yaml.safe_load(GAPS.read_text())["gaps"]


def register_ids():
    """This repository's ids and the pinned shared register's (lumilang-interfaces), through reqtrace's loader."""
    import reqtrace
    return {entry["id"] for entry in reqtrace.load_all()}


def counts(text):
    tally = {status: 0 for status in STATUSES}
    for row in contract_rows(text):
        tally[row["status"]] = tally.get(row["status"], 0) + 1
    return tally


def command_check():
    found, allowed = gather()
    text = CONTRACT.read_text()
    problems = judge_gaps(found, allowed) + judge_contract(text, register_ids()) + links_missing()
    for problem in problems:
        print("probecoverage:", problem)
    tally = counts(text)
    print(f"probecoverage: {'FAIL' if problems else 'ok'}: {sum(tally.values())} assertions ({tally['covered']} covered, {tally['partly']} partly, {tally['gap']} gap); "
          f"{len(found)} controller gaps held by {len(allowed)} entries")
    return 1 if problems else 0


def command_gaps():
    found, allowed = gather()
    for each in allowed:
        boards = found.get(each["key"], [])
        print(f"{each['key']} {each['issue']}: {len(boards)} boards: {', '.join(boards)}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    parser.add_argument("command", choices=["check", "gaps"])
    return {"check": command_check, "gaps": command_gaps}[parser.parse_args().command]()


if __name__ == "__main__":
    sys.exit(main())
