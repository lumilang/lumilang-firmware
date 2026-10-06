#!/usr/bin/env python3
"""tools/patsweep.py without valgrind: callgrind parsing, folding, slopes and what it calls a finding. @req MEA-7"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import patsweep as ps  # noqa: E402


def cg(n):
    """A callgrind file for one size: main -> ph_build -> intern (n calls) -> PLT stub -> memcmp (n*n calls)."""
    return "\n".join([
        "events: Ir",
        "fn=(1) main", "1 5", "cfn=(2) ph_build", "calls=1 1", f"2 {100 + 10 * n + 3 * n * n}",
        "fn=(2)", "3 100", "cfn=(3) intern.isra.0", f"calls={n} 1", f"4 {10 * n + 3 * n * n}",
        "fn=(3)", f"5 {10 * n}", "cfn=(4) 0x0000000000001040", f"calls={n * n} 1", f"6 {3 * n * n}",
        "fn=(4)", "cfn=(5) memcmp", f"calls={n * n} 1", f"7 {3 * n * n}",
        "fn=(5)", f"8 {3 * n * n}", ""])


class Sweep(unittest.TestCase):
    def runs(self):
        return [(n, *ps.fold(*ps.parse(cg(n)), "build")) for n in (16, 32, 64, 128, 256)]

    def test_fold_drops_the_event_and_its_callers_and_merges_clones(self):
        incl, calls, edges, top = self.runs()[0][1:]
        self.assertNotIn("main", incl)
        self.assertNotIn("ph_build", incl)
        self.assertIn("intern", incl)
        self.assertEqual(top, 100 + 160 + 3 * 256)
        self.assertEqual(edges[("intern", "memcmp")], 256, "the PLT stub is routed through")

    def test_slopes_name_the_quadratic_and_the_hidden_nesting(self):
        rows, hidden = ps.analyse(self.runs(), 1, {"intern": (0, "intern")}, "build")
        by = {r["fn"]: r for r in rows}
        self.assertAlmostEqual(by["memcmp"]["slope"], 2.0, places=2)
        self.assertAlmostEqual(by["intern"]["calls_slope"], 1.0, places=2)
        self.assertTrue(by["intern"]["finding"], "per intern it grows ~n^0.9: above a declared O(1)")
        self.assertEqual([(h["caller"], h["callee"]) for h in hidden], [("intern", "memcmp")])

    def test_a_cost_declared_per_the_event_holds_the_events_slope(self):
        rows, _ = ps.analyse(self.runs(), 1, {"intern": (2, "build")}, "build")
        self.assertFalse({r["fn"]: r for r in rows}["intern"]["finding"])

    def test_linear_is_not_a_finding(self):
        lin = [(n, {"f": 50 * n}, {"f": n}, {}, 50 * n) for n in (16, 32, 64, 128)]
        rows, hidden = ps.analyse(lin, 0, {"f": (1, "build")}, "build")
        self.assertAlmostEqual(rows[0]["slope"], 1.0, places=6)
        self.assertFalse(rows[0]["finding"])
        self.assertEqual(hidden, [])

    def test_fewer_than_three_points_is_no_slope(self):
        self.assertIsNone(ps.slope([16, 32], [1, 4]))

    def test_memo_drops_calls_cheaper_than_two_probes(self):
        runs = [(256, {"cheap": 6 * 1000, "dear": 5000 * 100}, {"cheap": 1000, "dear": 100}, {}, 1)]
        self.assertEqual([m["fn"] for m in ps.memo_rows(runs, 30)], ["dear"])


if __name__ == "__main__":
    unittest.main()
