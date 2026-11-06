#!/usr/bin/env python3
"""The ratchet names what failed, --lower-only only ever tightens it, --raise-only only ever records growth, and a gap to lv_scale only narrows."""
import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import suite  # noqa: E402


def result(**figures):
    """A run whose one scenario 's' carries these pool figures; the section figure rides along."""
    return {"sections": {"lumilang": {"bss": figures.pop("bss", 100)}},
            "scenarios": {"s": {"arms": {"lumilang": dict(figures)}}}}


BASE = {"figures": {"section/lumilang/bss": 1000, "s/lumilang/pool_used": 10000, "s/lumilang/pool_max": 10000}}


class Ratchet(unittest.TestCase):
    def test_lowered_figures_never_raise_drop_or_add(self):
        res = result(bss=1500, pool_used=8000, extra=1)  # bss worse, pool_used better, pool_max gone
        res["scenarios"]["s"]["arms"]["lumilang"]["ram_live"] = 5
        got = suite.lowered_figures(res, BASE)
        self.assertEqual(got["section/lumilang/bss"], 1000)
        self.assertEqual(got["s/lumilang/pool_used"], 8000)
        self.assertEqual(got["s/lumilang/pool_max"], 10000)
        self.assertNotIn("s/lumilang/ram_live", got)

    def test_failure_is_annotated_and_summarised(self):
        with tempfile.TemporaryDirectory() as tmp:
            summary = Path(tmp) / "summary.md"
            os.environ["GITHUB_STEP_SUMMARY"] = str(summary)
            try:
                out = io.StringIO()
                with redirect_stdout(out):
                    suite.publish_failure(["section/lumilang/bss: 9,184 -> 9,344 (+160, +1.7%)"], ["a/b/c"], [], "cmd")
            finally:
                del os.environ["GITHUB_STEP_SUMMARY"]
            self.assertIn("::error::lvglcmp regressed: section/lumilang/bss", out.getvalue())
            self.assertIn("::error::lvglcmp no longer measured: a/b/c", out.getvalue())
            text = summary.read_text()
            self.assertIn("| regressed | section/lumilang/bss", text)
            self.assertIn("`cmd`", text)

    def test_nothing_failed_writes_nothing(self):
        out = io.StringIO()
        with redirect_stdout(out):
            suite.publish_failure([], [], [], "cmd")
        self.assertEqual(out.getvalue(), "")

    def test_a_wider_gap_fails_and_a_held_one_passes(self):
        row = suite.gap_row(8000, 7500, {"reason": "r", "pr": "#1"})
        was = {"d/pool_used": row}
        for lumilang, widens in ((8000, False), (8100, False), (9000, True)):
            now = {"d/pool_used": suite.gap_row(lumilang, 7500, {"reason": "r", "pr": "#1"})}
            regressed, gone = suite.check_gaps(now, was)
            self.assertEqual(bool(regressed), widens, lumilang)
            self.assertEqual(gone, [])
        self.assertEqual(suite.check_gaps({}, was)[1], ["gap d/pool_used"])


class Recording(unittest.TestCase):
    """A change records what grew, the scheduled run what saved; neither moves the other's figures or the provenance."""
    DOCUMENT = {"taken": "then", "tier": "x86", "figures": {**BASE["figures"], "s/lumilang/ram_peak": 5000, "s/lumilang/ram_live": 5000},
                "gaps": {}, "target_gaps": {"t": 1}}

    def run_update(self, measured, **flags):
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "baseline.json"
            path.write_text(json.dumps(self.DOCUMENT))
            arguments = type("Args", (), {"baseline": str(path), "no_ir": False, "lower_only": False, "raise_only": False, **flags})
            with redirect_stdout(io.StringIO()):
                suite.update_baseline(arguments, {"taken": "now", "tier": "ci", "gaps": {}, **measured})
            return json.loads(path.read_text())

    def test_raise_only_records_growth_and_leaves_savings_and_provenance(self):
        measured = result(bss=2000, pool_used=8000, ram_peak=9000, ram_live=5001, ram_doc_peak=7)   # bss grew, pool_used saved, pool_max gone
        got = self.run_update(measured, raise_only=True)
        self.assertEqual(got["figures"], {"section/lumilang/bss": 2000, "s/lumilang/pool_used": 10000, "s/lumilang/ram_peak": 9000,
                                          "s/lumilang/ram_live": 5000, "s/lumilang/ram_doc_peak": 7})
        self.assertEqual((got["taken"], got["tier"], got["target_gaps"]), ("then", "x86", {"t": 1}))

    def test_lower_only_records_a_saving_and_leaves_growth_and_provenance(self):
        got = self.run_update(result(bss=2000, pool_used=8000, pool_max=10000), lower_only=True)
        self.assertEqual((got["figures"]["section/lumilang/bss"], got["figures"]["s/lumilang/pool_used"], got["taken"]), (1000, 8000, "then"))

    def test_the_partial_records_run_without_valgrind_and_keep_the_ir_figures(self):
        document = dict(self.DOCUMENT, figures={**self.DOCUMENT["figures"], "s/lumilang/ir": 123456})
        self.DOCUMENT, saved = document, self.DOCUMENT
        try:
            for flag in ("raise_only", "lower_only"):
                got = self.run_update(result(bss=1000, pool_used=10000, pool_max=10000, ram_peak=5000, ram_live=5000),
                                      no_ir=True, **{flag: True})
                self.assertEqual(got["figures"]["s/lumilang/ir"], 123456)
        finally:
            self.DOCUMENT = saved

    def test_a_regression_still_fails_and_a_full_update_refuses_no_ir(self):
        regressed, _, _, _ = suite.check(result(bss=2000, pool_used=10000, pool_max=10000), BASE)
        self.assertEqual(len(regressed), 1)
        with self.assertRaises(SystemExit):
            self.run_update(result(), no_ir=True)

    def test_raised_gaps_widen_and_drop_and_leave_a_narrower_gap(self):
        meta = {"reason": "r", "pr": "#1"}
        was = {"a/pool_used": suite.gap_row(8000, 7500, meta), "b/pool_used": suite.gap_row(8000, 7500, meta),
               "c/pool_used": suite.gap_row(8000, 7500, meta)}
        now = {"a/pool_used": suite.gap_row(9000, 7500, meta), "b/pool_used": suite.gap_row(7600, 7500, meta)}
        got = suite.raised_gaps(now, was)
        self.assertEqual((got["a/pool_used"], got["b/pool_used"], "c/pool_used" in got), (now["a/pool_used"], was["b/pool_used"], False))


if __name__ == "__main__":
    unittest.main()
