#!/usr/bin/env python3
"""Build and run test_ota_screen.c on the records build: an update clears the glass, a failed one restores it (OTA-14).

    python3 panel/test/test_ota_screen.py

@req OTA-14
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    # glibc's per-thread cache counts a freed chunk as in use: with it off the heap the clear frees is read
    sys.exit(run("test_ota_screen", __doc__, env={"GLIBC_TUNABLES": "glibc.malloc.tcache_count=0"}, records=True))
