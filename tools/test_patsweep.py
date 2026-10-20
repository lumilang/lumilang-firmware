#!/usr/bin/env python3
"""tools/patsweep.py and tools/stresscorpus.py without valgrind: callgrind parsing, folding, slopes, what it calls a
finding, the stress documents' limits and the corpus comparison. @req MEA-7"""
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import patsweep as ps  # noqa: E402
import stresscorpus as sc  # noqa: E402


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
    def test_a_refused_counter_of_zero_is_not_a_refusal(self):
        self.assertFalse(ps.was_refused('@@PHASES {"ok":true,"scaled":{"misses":0,"refused":0,"unsteady":0}}'))
        self.assertTrue(ps.was_refused("W (lumilang) document refused (9000 bytes, 4000 free)"))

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


def walk(v):
    yield v
    for c in (v.values() if isinstance(v, dict) else v if isinstance(v, list) else ()):
        yield from walk(c)


class Stress(unittest.TestCase):
    def test_each_document_says_what_it_covers_and_stays_within_the_declared_limits(self):
        for name, (_, covers) in sc.STRESS.items():
            doc, st, patch = sc.stress_doc(name)
            nodes = [v for v in walk(doc) if isinstance(v, dict) and "type" in v]
            self.assertTrue(covers, name)
            self.assertLessEqual(len(doc.get("layers", [])), 4, name)
            self.assertTrue(all(len(v["expr"]) <= 200 for v in walk(doc) if isinstance(v, dict) and "expr" in v), name)
            self.assertTrue(all(len(n.get("children", ())) <= (1024 if n["type"] == "shapes" else 64)
                                and n.get("count", 0) <= 16 and len(n.get("points", ())) <= 16
                                and (not isinstance(n.get("class"), list) or len(n["class"]) <= 8)
                                for n in nodes), name)
            self.assertNotEqual(st, patch, name)

    def test_compare_refuses_an_event_grown_past_the_threshold(self):
        with tempfile.TemporaryDirectory() as d:
            res = lambda ir: {"st:a": {"events": {"build": {"ir": 1000}, "patch": {"ir": ir}}}}  # noqa: E731
            for tag, ir in (("b", 1000), ("same", 1000), ("ok", 1009), ("bad", 1011)):
                Path(d, tag).write_text(json.dumps(res(ir)))
            args = lambda after: sc.main(["compare", str(Path(d, "b")), str(Path(d, after))])  # noqa: E731
            self.assertEqual([args("same"), args("ok"), args("bad")], [0, 0, 1])


if __name__ == "__main__":
    unittest.main()
