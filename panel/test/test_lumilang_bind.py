#!/usr/bin/env python3
"""Build and run test_lumilang_bind.c: `bind` on a slider or arc on the records build.

    python3 panel/test/test_lumilang_bind.py            build and run
    python3 panel/test/test_lumilang_bind.py --help     this text

A finger writes the bound key and every reader follows in the frame; nothing is reported unless asked.

@req UI-141
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_bind", __doc__, records=True))
