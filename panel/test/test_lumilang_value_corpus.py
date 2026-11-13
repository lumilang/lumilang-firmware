#!/usr/bin/env python3
"""Build and run test_lumilang_value_corpus.c: lumilang/value_corpus.json read case by case (FMT-29, V5.1).

    python3 panel/test/test_lumilang_value_corpus.py

@req FMT-29
"""

import sys

from lumilang_cc import ROOT, run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_value_corpus", __doc__, env={"LUMILANG_VALUE_CORPUS": str(ROOT / "lumilang" / "value_corpus.json")},
                 records=True))
