#!/usr/bin/env python3
"""Build and run test_lumilang_repeat.c: UI-51's `repeat` node and `at`, LVGL faked.

    python3 panel/test/test_lumilang_repeat.py            build and run
    python3 panel/test/test_lumilang_repeat.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_repeat.py --where    the cc and sources it found
    python3 panel/test/test_lumilang_repeat.py --help     this text

Exits non-zero if the build fails or any check does.

@req UI-51

Same shape as test_lumilang_dev3.py next to it: a plain `cc` unit test, built
against the real lumilang.c and a faked LVGL (panel/test/lvmock/).
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_repeat", __doc__))
