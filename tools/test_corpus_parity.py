#!/usr/bin/env python3
"""test_corpus_parity - the corpus parity tool reports a doctored head harness; fake harnesses, no build.  @req UI-156"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import corpus_parity  # noqa: E402


class Parity(unittest.TestCase):
    def test_a_doctored_head_is_reported_and_an_equal_one_is_not(self):
        corpus_parity.selftest()


if __name__ == "__main__":
    unittest.main()
