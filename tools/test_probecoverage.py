#!/usr/bin/env python3
# @req WEB-99
"""Tests for tools/probecoverage.py: the committed tree balances, and each mutant (a touch family or a display driver the probe loses, a driver that lands
while its gap is listed, a gap nobody names, a contract row that names nothing real) turns the check red. Host only: nothing here ran on glass."""
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hwsupport  # noqa: E402
import probecoverage  # noqa: E402
import probeparity  # noqa: E402

failures = []


def check(condition, claim):
    if not condition:
        failures.append(claim)


class Tree:
    """The committed tree, read once, and the findings a mutated copy of it gives."""

    def __init__(self):
        self.support, self.boards, self.gate = hwsupport.support(), hwsupport.load_boards(), probeparity.probe_gate()
        self.source = probecoverage.TOUCH_SOURCE.read_text()
        self.contract = probecoverage.CONTRACT.read_text()
        self.allowed = probecoverage.yaml.safe_load(probecoverage.GAPS.read_text())["gaps"]
        self.register = probecoverage.register_ids()
        self.found = self.findings()

    def findings(self, touch_source=None, run_gate=None, rows=None):
        touch = probecoverage.touch_findings(self.support, self.boards, touch_source or self.source)
        return {**touch, **probecoverage.display_findings(self.support, run_gate or self.gate, rows)}

    def problems(self, found=None, allowed=None):
        return probecoverage.judge_gaps(self.found if found is None else found, self.allowed if allowed is None else allowed)


def probe_loses_a_driver(tree):
    """A supported controller removed from the probe: its boards appear and the check names them."""
    lost = tree.findings(touch_source=tree.source.replace("board_io_touch_is_i2c(board_io_touch_kind(name))", "false"))
    for name in ("FT5x06", "CST816", "GT911"):
        check(lost.get(f"touch:{name}") and any(f"touch:{name}" in each for each in tree.problems(lost)), f"removing {name} from the probe is not caught")
    check(tree.problems(tree.findings(touch_source=tree.source.replace('"XPT2046"', '""'))), "removing the SPI XPT2046 test is not caught")
    check(tree.problems(tree.findings(touch_source=tree.source.replace("BOARD_IO_TOUCH_STMPE610", "BOARD_IO_TOUCH_UNKNOWN"))), "removing the SPI STMPE610 test is not caught")
    rows = tree.support.manifest["display"]["rows"]
    check(any(each["family"] == "st7789" for each in rows), "no st7789 driver row to remove")
    lost_driver = [{**each, "firmwares": ["panel"]} if each["family"] == "st7789" else each for each in rows]
    check(tree.problems(tree.findings(rows=lost_driver)), "removing a display driver from the probe is not caught")
    check(tree.problems(tree.findings(run_gate={**tree.gate, ("ESP32-S3", "spi"): False})), "closing a bus on the probe is not caught")


def gaps_ratchet(tree):
    """A driver that lands makes its entry stale; an entry without an issue, or a finding nobody listed, fails."""
    stale = [*tree.allowed, {"key": "display:spi@ESP32-P4", "issue": "display-fleet#2600", "why": "closed"}]
    check(any("display:spi@ESP32-P4" in each and "delete" in each for each in tree.problems(allowed=stale)), "an entry the probe now covers stays listed")
    check(tree.problems(allowed=[each for each in tree.allowed if each["key"] != "display:qspi@ESP32-S3"]), "a gap nobody names passes")
    check(tree.problems(allowed=[{**each, "issue": None} for each in tree.allowed]), "an entry with no issue passes")


def contract_points_at_nothing(tree):
    """Every kind of row that names nothing real."""
    contract = tree.contract
    for what, broken in (("a missing test", contract.replace("tools/test_page_gate.js", "tools/test_nothing.js", 1)),
                         ("an unknown requirement", contract.replace("HW-147", "HW-99999", 1)),
                         ("an unknown status", contract.replace("| covered |", "| done |", 1)),
                         ("a gap without an issue", contract.replace("display-fleet#4506", "", 1)),
                         ("an issue with no line in the list", re.sub(r"^- display-fleet#4506 .*$", "", contract, flags=re.M)),
                         ("an unknown tier", contract.replace("| page harness | covered |", "| nowhere | covered |", 1))):
        check(probecoverage.judge_contract(broken, tree.register), f"{what} passes")
    check(probecoverage.judge_contract("no table here", tree.register), "an empty contract passes")


def main():
    started = time.time()
    tree = Tree()
    check(not tree.problems(), f"the committed gaps do not balance: {tree.problems()}")
    check(not probecoverage.judge_contract(tree.contract, tree.register) and not probecoverage.links_missing(), "the committed contract or its links fail")
    check(tree.found.get("display:qspi@ESP32-S3"), "no QSPI gap found: the mutants below prove nothing")
    for mutants in (probe_loses_a_driver, gaps_ratchet, contract_points_at_nothing):
        mutants(tree)
    if time.time() - started > 10:
        failures.append(f"the tests took {time.time() - started:.1f} s, over the 10 s budget")
    for failure in failures:
        print("FAIL:", failure)
    print(f"test_probecoverage: {'FAIL' if failures else 'ok'} in {time.time() - started:.1f} s")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
