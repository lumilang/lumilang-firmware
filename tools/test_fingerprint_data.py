#!/usr/bin/env python3
# @req HW-146 @req CI-42
"""Tests for tools/fingerprint_data.py: lumilang-tools' corpus, library and vectors are not in git, and ensure() writes them from this tree's boards. Host only."""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import fingerprint_data  # noqa: E402

PACKAGE = "lumilang-tools/packages/board-fingerprint"


def main():
    tracked = subprocess.run(["git", "-C", str(ROOT / "lumilang-tools"), "ls-files", "packages/board-fingerprint/corpus.json", "packages/board-fingerprint/library.json"],
                             capture_output=True, text=True, check=True).stdout.split()
    assert not tracked, f"lumilang-tools tracks generated files: {tracked}"
    target = ROOT / PACKAGE / "corpus.json"
    target.unlink(missing_ok=True)
    fingerprint_data.ensure()
    assert target.is_file() and target.stat().st_size > 10000, "ensure() did not write corpus.json"
    for name in fingerprint_data.GENERATED:
        assert (ROOT / PACKAGE / name).is_file(), name
    stamp = target.stat().st_mtime_ns
    fingerprint_data.ensure()
    assert target.stat().st_mtime_ns == stamp, "a second ensure() regenerated although nothing changed"
    print("fingerprint_data: ok")


if __name__ == "__main__":
    main()
