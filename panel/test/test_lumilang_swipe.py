#!/usr/bin/env python3
"""Build and run test_lumilang_swipe.c: a document swipe's local `set`, on the records build.

    python3 panel/test/test_lumilang_swipe.py            build and run
    python3 panel/test/test_lumilang_swipe.py --help     this text

A swipe writes its key and the page changes with nothing sent; rapid swipes
change once each; an `emit` beside the set reports the value; an emit-only
swipe is unchanged. A drag or `touch-action: none` claims its gesture strip
back where panel_gesture.c asks.

@req UI-53 @req UI-4
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_swipe", __doc__, records=True))
