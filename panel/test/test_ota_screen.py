#!/usr/bin/env python3
"""Build and run test_ota_screen.c: an accepted update clears the glass and a failed one restores it (OTA-14).

    python3 panel/test/test_ota_screen.py

@req OTA-14
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_ota_screen", __doc__))
