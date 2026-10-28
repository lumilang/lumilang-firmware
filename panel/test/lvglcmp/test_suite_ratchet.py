#!/usr/bin/env python3
"""The ratchet names what failed, --lower-only only ever tightens it, and a gap to lv_scale only narrows."""
import io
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


if __name__ == "__main__":
    unittest.main()
