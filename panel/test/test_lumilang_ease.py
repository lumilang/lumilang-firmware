#!/usr/bin/env python3
"""Build and run test_lumilang_ease.c: an eased binding's sweep, frame by frame, on the records build.

    python3 panel/test/test_lumilang_ease.py            build and run
    python3 panel/test/test_lumilang_ease.py --help     this text

One animation per eased binding or repeat instance; each frame moves every reader of it, in its own
instance, and nothing that reads another key.

@req UI-49
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_ease", __doc__, records=True))
