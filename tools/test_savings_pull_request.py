#!/usr/bin/env python3
"""test_savings_pull_request - the pull request for lowered baselines opens only with a token, a change and no open one. @req CI-40"""
import os
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL = Path(__file__).resolve().parent / "savings_pull_request.py"


class SavingsPullRequest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        root = Path(self.directory.name)
        self.remote, self.work, self.log = root / "remote.git", root / "work", root / "gh.log"
        subprocess.run(["git", "init", "-q", "--bare", "-b", "main", self.remote], check=True)
        subprocess.run(["git", "clone", "-q", self.remote, self.work], check=True, capture_output=True)
        (self.work / "baseline.json").write_text("1\n")
        for command in (["add", "baseline.json"], ["-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "one"],
                        ["push", "-q", "origin", "HEAD:main"]):
            subprocess.run(["git", *command], cwd=self.work, check=True)
        self.first_main = self.main_commit()
        stub = root / "bin" / "gh"
        stub.parent.mkdir()
        stub.write_text(f'#!/bin/sh\necho "$@" >> {self.log}\n[ "$2" = list ] && echo "$OPEN_HEADS"\n[ "$2" = create ] && echo https://example/pull/1\nexit 0\n')
        stub.chmod(stub.stat().st_mode | stat.S_IEXEC)
        self.path = f"{stub.parent}{os.pathsep}{os.environ['PATH']}"

    def tearDown(self):
        self.directory.cleanup()

    def run_tool(self, token=True, open_heads=""):
        environment = {**os.environ, "PATH": self.path, "OPEN_HEADS": open_heads}
        environment.pop("BASELINE_BOT_TOKEN", None)
        if token:
            environment["BASELINE_BOT_TOKEN"] = "unused"
        done = subprocess.run([sys.executable, TOOL, "--name", "panel", "baseline.json"], cwd=self.work,
                              env=environment, capture_output=True, text=True)
        self.assertEqual(done.returncode, 0, done.stderr)
        return done.stdout

    def calls(self):
        return self.log.read_text().splitlines() if self.log.exists() else []

    def main_commit(self):
        return subprocess.run(["git", "rev-parse", "main"], cwd=self.remote, capture_output=True, text=True, check=True).stdout

    def test_no_change_opens_nothing(self):
        self.assertIn("nothing was lowered", self.run_tool())
        self.assertEqual(self.calls(), [])

    def test_a_change_without_a_token_only_warns(self):
        (self.work / "baseline.json").write_text("0\n")
        self.assertIn("BASELINE_BOT_TOKEN is not set", self.run_tool(token=False))
        self.assertEqual(self.calls(), [])

    def test_a_change_with_a_token_opens_an_auto_merge_pull_request(self):
        (self.work / "baseline.json").write_text("0\n")
        self.assertIn("https://example/pull/1", self.run_tool())
        remote = subprocess.run(["git", "branch", "--list", "record-savings/*"], cwd=self.remote,
                                capture_output=True, text=True, check=True).stdout
        self.assertIn("record-savings/panel/", remote)
        self.assertTrue(any(call.startswith("pr merge --auto --squash") for call in self.calls()))
        self.assertEqual(self.main_commit(), self.first_main)

    def test_an_open_pull_request_of_the_same_name_blocks_another(self):
        (self.work / "baseline.json").write_text("0\n")
        self.assertIn("still open", self.run_tool(open_heads="record-savings/panel/20260101-000000"))
        self.assertFalse(any(call.startswith("pr create") for call in self.calls()))


if __name__ == "__main__":
    unittest.main()
