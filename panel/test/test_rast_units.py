#!/usr/bin/env python3
"""Build and run test_rast_units.c: UI-181's two draw units on the host LVGL.

    python3 panel/test/test_rast_units.py            build and run
    python3 panel/test/test_rast_units.py --keep     ...and keep the binary
    python3 panel/test/test_rast_units.py --where    the cc and sources it found
    python3 panel/test/test_rast_units.py --help     this text

Exits non-zero if the build fails or a picture differs.

@req UI-181
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_rast_units", __doc__, records=True, cflags=["-pthread"],
                 env={"GLIBC_TUNABLES": "glibc.malloc.tcache_count=0"}))
