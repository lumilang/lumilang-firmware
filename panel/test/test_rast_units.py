#!/usr/bin/env python3
"""Build and run test_rast_units.c on the host LVGL: UI-181's two draw units, and UI-93's pixel size of each format a span writes.

    python3 panel/test/test_rast_units.py            build and run
    python3 panel/test/test_rast_units.py --keep     ...and keep the binary
    python3 panel/test/test_rast_units.py --where    the cc and sources it found
    python3 panel/test/test_rast_units.py --help     this text

Exits non-zero if the build fails, a picture differs or a format's pixel size is not LVGL's.

@req UI-181 @req UI-93
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_rast_units", __doc__, records=True, cflags=["-pthread"],
                 env={"GLIBC_TUNABLES": "glibc.malloc.tcache_count=0"}))
