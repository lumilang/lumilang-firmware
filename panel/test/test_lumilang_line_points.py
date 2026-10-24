#!/usr/bin/env python3
"""Build and run test_lumilang_line_points.c twice: a line's turned, polar and plain points against a double reference,
once through the float path (an FPU's) and once through the integer one (LUMILANG_LINE_Q16, an esp32c3's, #3409).

    python3 panel/test/test_lumilang_line_points.py            build and run both
    python3 panel/test/test_lumilang_line_points.py --where    the cc and the sources
    python3 panel/test/test_lumilang_line_points.py --help     this text

Exits non-zero if a build fails or any check does.

@req UI-50
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    first = run("test_lumilang_line_points", __doc__, cflags=["-DLUMILANG_LINE_Q16=0"])
    sys.exit(first if first is None or first else run("test_lumilang_line_points", __doc__, cflags=["-DLUMILANG_LINE_Q16=1"]))
