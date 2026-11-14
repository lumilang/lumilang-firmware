#!/usr/bin/env python3
"""Build and run test_lumilang_global.c: global state (UI-89), on the records build.

    python3 panel/test/test_lumilang_global.py            build and run
    python3 panel/test/test_lumilang_global.py --keep     ...and keep the binary

A document reads the host keys it declares in `globals`; a moved one patches in place, and a set
nothing reads costs no patch, build or redraw.

@req UI-89
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_global", __doc__, records=True))
