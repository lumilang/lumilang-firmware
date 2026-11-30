#!/usr/bin/env python3
"""Build and run test_lumilang_lifetime.c: nothing a screen holds is used after it is let go of, on the records build.

    python3 panel/test/test_lumilang_lifetime.py            build and run
    python3 panel/test/test_lumilang_lifetime.py --keep     ...and keep the binary (`<binary> CASE` runs one case)
    python3 panel/test/test_lumilang_lifetime.py --where    the cc and sources it found
    python3 panel/test/test_lumilang_lifetime.py --help     this text

Exits non-zero if the build fails or any case does, a sanitizer's report included.

@req SEC-28
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    # malloc_fill_byte=1: a field nothing wrote reads as a small number a document can hold, not a pattern none does
    sys.exit(run("test_lumilang_lifetime", __doc__, records=True,
                 env={"ASAN_OPTIONS": "detect_leaks=0:malloc_fill_byte=1:max_malloc_fill_size=65536"},
                 cflags=["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-O0", "-g"]))
