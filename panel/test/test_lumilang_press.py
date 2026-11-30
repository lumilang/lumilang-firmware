#!/usr/bin/env python3
"""Build and run test_lumilang_press.c: a drag's release, tap and cancel on the records build.

    python3 panel/test/test_lumilang_press.py            build and run
    python3 panel/test/test_lumilang_press.py --help     this text

What the keys hold and what is reported when the finger lifts, is taken away, or hands the press to a scroll, that a
`pressed` key never outlives its press, and which actions a button's press delivers (lumilang/examples/button-events).

@req UI-57 @req UI-196 @req UI-197
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_press", __doc__, records=True))
