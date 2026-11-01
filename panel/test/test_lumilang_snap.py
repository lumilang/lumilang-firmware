#!/usr/bin/env python3
"""Build and run test_lumilang_snap.c: a snapping scroller moves one page per swipe, LVGL faked.

    python3 panel/test/test_lumilang_snap.py            build and run
    python3 panel/test/test_lumilang_snap.py --help     this text

A release settles on the page the swipe began on or its neighbour, never past it, on each axis a
scroller scrolls; hidden, floating and unsnappable children are no page; a throw is judged from the
press's own start.

@req UI-5
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_snap", __doc__))
