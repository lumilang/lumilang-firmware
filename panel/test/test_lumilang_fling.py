#!/usr/bin/env python3
"""Build and run test_lumilang_fling.c: a drag released with fling, frame by frame, on the records build.

    python3 panel/test/test_lumilang_fling.py            build and run
    python3 panel/test/test_lumilang_fling.py --help     this text

The speed over the last 100 ms, the cap, the decay rescaled to land on a step, the end stop, a finger that
stopped, and a touch that stops the fling; frames are delivered by hand.

@req UI-91
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_fling", __doc__, records=True))
