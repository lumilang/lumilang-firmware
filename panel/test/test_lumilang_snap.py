#!/usr/bin/env python3
"""Build and run test_lumilang_snap.c: a snapping scroller moves one page per swipe, on the records build.

    python3 panel/test/test_lumilang_snap.py            build and run
    python3 panel/test/test_lumilang_snap.py --help     this text

A lift rests on the page nearest where the swipe would carry it, never past the page the swipe began on or its
neighbour, along the axis the scroller scrolls; hidden and `at`-placed children are no page; a swipe is judged from
its press's own start, once.

@req UI-5
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_snap", __doc__, records=True))
