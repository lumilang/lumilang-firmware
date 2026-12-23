#!/usr/bin/env python3
"""corpus_parity's document list: it holds the engine submodule's examples, stays above its floor, and refuses a tree without the engine.
@req UI-156
"""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import corpus_parity  # noqa: E402

# 751 on 2026-12-23 (227 firmware + 524 engine documents); 700 lets documents come and go, and losing the engine's 524 falls far under it.
FLOOR = 700


class CorpusList(unittest.TestCase):
    def test_the_list_holds_the_engines_examples_and_stays_above_its_floor(self):
        names = corpus_parity.documents(ROOT, None)
        self.assertTrue(any(name.startswith("lumilang/examples/") for name in names), "no document of the engine's lumilang/examples")
        self.assertGreaterEqual(len(names), FLOOR, f"{len(names)} documents, under the floor of {FLOOR}")
        self.assertEqual(len(names), len(set(names)), "a document is listed twice")
        self.assertTrue(all((ROOT / name).is_file() for name in names), "a listed name does not open under the tree")

    def test_a_tree_without_the_engine_is_refused_not_listed_short(self):
        with tempfile.TemporaryDirectory() as folder:
            subprocess.run(["git", "init", "-q", folder], check=True)
            with self.assertRaises(SystemExit):
                corpus_parity.documents(Path(folder), None)


if __name__ == "__main__":
    unittest.main()
