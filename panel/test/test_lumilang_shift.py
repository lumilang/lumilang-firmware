#!/usr/bin/env python3
"""Build and run test_lumilang_shift.c: the keyboard's shift on the records build.

    python3 panel/test/test_lumilang_shift.py            build and run
    python3 panel/test/test_lumilang_shift.py --help     this text

The capital of every Latin-1 character, and a shift tapped on the keys: one capital, then small again.

@req UI-106
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_shift", __doc__, records=True))
