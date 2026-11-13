#!/usr/bin/env python3
"""Build and run test_lumilang_value_v5.c: value strings (FMT-29, V5.1) drawn on the records build.

    python3 panel/test/test_lumilang_value_v5.py

@req FMT-29
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_value_v5", __doc__, records=True))
