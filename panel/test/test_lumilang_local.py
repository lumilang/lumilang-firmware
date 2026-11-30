#!/usr/bin/env python3
"""Build and run test_lumilang_local.c: a drag's keys, reserved at its press, on the records build.

    python3 panel/test/test_lumilang_local.py            build and run
    python3 panel/test/test_lumilang_local.py --help     this text

A drag allocates nothing in the store as it moves; a document that writes nothing holds no table.

@req UI-57
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_local", __doc__, records=True))
