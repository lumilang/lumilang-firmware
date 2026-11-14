#!/usr/bin/env python3
"""Build and run test_lumilang_line_points.c: a line's turned, polar and plain points against a double reference,
through the integer path every chip takes (#3409), on the records build.

    python3 panel/test/test_lumilang_line_points.py            build and run it
    python3 panel/test/test_lumilang_line_points.py --where    the cc and the sources
    python3 panel/test/test_lumilang_line_points.py --help     this text

Exits non-zero if the build fails or any check does.

@req UI-50
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_line_points", __doc__, records=True))
