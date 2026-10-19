#!/usr/bin/env python3
# @req HW-152
"""Tests for tools/probeparity.py: the committed gaps file balances the code, and each mutant (a driver the probe loses, a gap nobody
names, a closed gap left listed, a table that lies about a bus) is caught. Host only: nothing here ran on glass."""
import copy
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hwsupport  # noqa: E402
import probeparity  # noqa: E402

fails = []


def check(ok, what):
    if not ok:
        fails.append(what)


def main():
    sources = probeparity.read_sources()
    gate = probeparity.probe_gate()
    belief = probeparity.service_belief(gate)
    with tempfile.TemporaryDirectory() as directory:
        manifest, _ = hwsupport.build(directory)
    gaps = probeparity.load_gaps()
    rows = probeparity.matrix_rows(manifest, sources, gate, belief)
    check(not probeparity.check_belief(gate, belief, gaps) and not probeparity.judge(rows, gaps), "the committed tree is not balanced")

    open_rows = [entry for entry in rows if entry["finding"] and entry["finding"] != "policy"]
    check(open_rows, "no open gap: the mutants below prove nothing")
    check(any("no entry" in problem or "names" in problem for problem in probeparity.judge(rows, [])), "gaps nobody names pass")
    check(probeparity.judge(rows, gaps + [{"id": "G-99", "keys": ["bus:none:open"], "issue": "display-fleet#1", "why": "x"}]), "an entry no row needs passes")
    check(probeparity.judge(rows, [{**gap, "issue": None, "policy": False} for gap in gaps if gap.get("issue")] + [gap for gap in gaps if not gap.get("issue")]), "an entry with no issue and no policy passes")

    lying = copy.deepcopy(belief)
    key = next(iter(lying))
    lying[key] = not lying[key]
    check(probeparity.check_belief(gate, lying), "a table that disagrees with the probe's gate passes")

    lost = dict(sources, probe=sources["probe"].replace("board_io_spi_bus_open", ""))
    check(probeparity.matrix_rows(manifest, lost, gate, belief) != rows, "a bus the probe loses leaves the matrix unchanged")
    undrawn = dict(sources, probe=sources["probe"].replace("board_io_dsi_open", ""))
    check(probeparity.judge(probeparity.matrix_rows(manifest, undrawn, gate, belief), gaps), "a DSI open the probe loses is not caught")
    unlit = dict(sources, probe=sources["probe"].replace("board_io_expander_lines_start", ""))
    check(probeparity.judge(probeparity.matrix_rows(manifest, unlit, gate, belief), gaps), "expander lines the probe loses are not caught")
    uninit = dict(sources, probe=sources["probe"].replace("init_port", ""))
    check(probeparity.judge(probeparity.matrix_rows(manifest, uninit, gate, belief), gaps), "init over expander the probe loses are not caught")

    if fails:
        print("\n".join("FAIL " + what for what in fails))
        sys.exit(1)
    print("probeparity tests passed")


main()
