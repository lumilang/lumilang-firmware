#!/usr/bin/env python3
"""test_patbench - the reference documents, their patches, the tolerance and the history, with no renderer.

Plain unittest, runs anywhere: `python3 tools/test_patbench.py`.  @req MEA-5
"""
import csv
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import patbench as pb                                       # noqa: E402


class Documents(unittest.TestCase):
    def test_gen_is_byte_identical_across_runs(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            pb.gen(a), pb.gen(b)
            fa = sorted(p.name for p in Path(a).iterdir())
            self.assertEqual(fa, sorted(p.name for p in Path(b).iterdir()))
            for n in fa:
                self.assertEqual((Path(a) / n).read_bytes(), (Path(b) / n).read_bytes(), n)

    def test_every_case_has_a_touching_and_an_unrelated_patch(self):
        for case, p, n in pb.cases():
            st, touch, unrel = pb.states_of(p, n)
            self.assertNotEqual(st, touch, case)
            self.assertEqual({k for k in unrel if unrel[k] != st.get(k)}, {"other"}, case)
            self.assertNotIn("other", json.dumps(pb.doc_of(p, n)), f"{case}: something reads `other`")

    def test_shape_cases_hold_their_element_count(self):
        def count(d):
            if isinstance(d, list):
                return sum(count(x) for x in d)
            if not isinstance(d, dict):
                return 0
            if d.get("type") == "repeat":
                return d["count"] * count(d["children"])
            return (d.get("type") in ("box", "polygon")) + count(d.get("children", []))
        for case, p, n in pb.cases():
            if p in ("run_written", "run_flat", "shapes_static", "exprs_many", "points_expr", "hidden_shapes",
                     "group_binding", "repeat_binding", "tick_group", "widgets_boxes"):
                self.assertEqual(count(pb.doc_of(p, n)["root"]["children"]), n, case)

    def test_an_instrument_pattern_is_its_example_at_the_examples_size(self):
        """The radar's and the attitude dial's patterns are their examples' committed documents at the examples'
        size (#1660): either radar pattern, trail under or over the rings, is the radar as it is built today."""
        ex = Path(__file__).resolve().parent.parent / "lumilang" / "examples"

        def canon(x):
            if isinstance(x, dict):
                return {k: canon(v) for k, v in x.items() if k != "_doc"}
            if isinstance(x, list):
                return [canon(v) for v in x]
            if isinstance(x, str):
                return "".join(x.split())
            return int(x) if isinstance(x, float) and x == int(x) else x

        def doc(name):
            return json.loads((ex / name / f"{name}.lumi.json").read_text())
        radar = canon({k: doc("instrument_radar")[k] for k in ("classes", "root")})
        self.assertIn(radar, [canon({k: pb.doc_of(p, 3)[k] for k in ("classes", "root")})
                              for p in ("radar_sweep", "radar_sweep_over")])
        att = doc("instrument_attitude")
        self.assertEqual(canon({k: att[k] for k in ("classes", "root")}),
                         canon({k: pb.doc_of("attitude_dial", 8)[k] for k in ("classes", "root")}))


class Tolerance(unittest.TestCase):
    def test_counts_are_exact_bytes_and_instructions_have_slack(self):
        self.assertEqual(pb.over("ir_build", 1_000_000, 1_009_999), 0)
        self.assertGreater(pb.over("ir_build", 1_000_000, 1_010_001), 0)
        self.assertLess(pb.over("wi_patch", 1_000_000, 989_999), 0)
        self.assertEqual(pb.over("heap_peak", 1000, 1016), 0)
        self.assertGreater(pb.over("heap_peak", 1000, 1017), 0)
        self.assertEqual(pb.over("heap_peak", 100_000, 100_500), 0)
        self.assertGreater(pb.over("widgets", 10, 11), 0)

    def test_compare_names_regressions_skips_and_new_cases(self):
        base = {"wamr": {"a@1": {"status": "ok", "heap_peak": 1000}, "n@1": {"status": "skipped"}}}
        res = {"wamr": {"a@1": {"status": "ok", "heap_peak": 2000}, "n@1": {"status": "skipped"},
                        "b@1": {"status": "ok", "heap_peak": 5}}}
        v = {(r[1], r[2]): r[5] for r in pb.compare(base, res)}
        self.assertEqual(v[("a@1", "heap_peak")], "regressed")
        self.assertEqual(v[("n@1", "status")], "skipped")
        self.assertEqual(v[("b@1", "status")], "new")


class History(unittest.TestCase):
    def test_rows_are_appended_after_what_is_there(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "h.csv"
            c0 = pb.cases()[0][0]
            res = {"wamr": {c0: {"status": "ok", "heap_peak": 7}}}
            pb.append_history(res, {"commit": "zzz", "commit_date": "2030", "subject": "s", "pr": ""}, path)
            pb.append_history(res, {"commit": "aaa", "commit_date": "2020", "subject": "s", "pr": ""}, path)
            with path.open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual([r["commit"] for r in rows], ["zzz", "aaa"])   # never re-sorted by date or sha
            self.assertEqual(rows[0]["heap_peak"], "7")


if __name__ == "__main__":
    unittest.main()
