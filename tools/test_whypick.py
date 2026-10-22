#!/usr/bin/env python3
"""tools/whypick.py: the story, its redaction and its refusals. About 0.2 s, no network. @req DEV-37"""
import contextlib
import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import whypick  # noqa: E402

FIXTURE = TOOLS / "whypick_fixture.jsonl"


def run_tool(*arguments):
    return subprocess.run([sys.executable, str(TOOLS / "whypick.py"), *arguments], capture_output=True, text=True)


class WhypickTest(unittest.TestCase):
    def test_selftest_passes(self):
        self.assertEqual(run_tool("--selftest").returncode, 0)

    def test_old_row_says_no_reason_and_new_row_gives_it(self):
        text = whypick.tell(*whypick.load_export(FIXTURE))
        self.assertIn("Step 0: the probe's first look [reason missing]", text)
        self.assertIn("Step 1: the page took step 'lamp' [reason missing]", text)
        self.assertIn("Step 2: the page took step 'draw'\n", text)
        self.assertIn("2 of 3 steps have no reason recorded.", text)
        self.assertIn("board_b 2 -> 1", text)

    def test_nothing_secret_is_printed(self):
        text = whypick.tell(*whypick.load_export(FIXTURE))
        self.assertEqual([secret for secret in whypick.LEAKS if secret in text], [])

    def test_selftest_fails_when_redaction_is_gone(self):
        original, report = whypick.SECRETS, io.StringIO()
        whypick.SECRETS = ()
        try:
            with contextlib.redirect_stderr(report):
                self.assertEqual(whypick.selftest(), 1)
        finally:
            whypick.SECRETS = original
        self.assertEqual(report.getvalue(), f"selftest FAILED: leaked {list(whypick.LEAKS)}, missing []\n")

    def test_unreadable_input_fails_the_exit_code(self):
        with tempfile.TemporaryDirectory() as folder:
            broken, empty = Path(folder, "broken.jsonl"), Path(folder, "empty.jsonl")
            broken.write_text('{"session": {}}\nnot json\n')
            empty.write_text('{"session": {}}\n')
            for path in (Path(folder, "missing.jsonl"), broken, empty):
                outcome = run_tool(str(path))
                self.assertEqual((outcome.returncode, outcome.stdout), (2, ""), path.name)
                self.assertIn("whypick:", outcome.stderr)


if __name__ == "__main__":
    unittest.main()
