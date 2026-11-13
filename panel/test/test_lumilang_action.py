#!/usr/bin/env python3
"""Build and run test_lumilang_action.c: what a built document carries, on the records build.

    python3 panel/test/test_lumilang_action.py            build and run
    python3 panel/test/test_lumilang_action.py --help     this text

The verbs, the `note` and the names a document's ids become, read off the records' dump rows; a line's, a polygon's
and a route's points and strokes, read off the pixels the frame drew (lumilang_records_rig.h).

@req UI-5
@req FMT-1
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_action", __doc__, records=True))
