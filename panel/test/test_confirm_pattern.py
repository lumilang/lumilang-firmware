#!/usr/bin/env python3
"""Build and run test_confirm_pattern.c: the board-settings test's picture on the records build.

    python3 panel/test/test_confirm_pattern.py            build and run
    python3 panel/test/test_confirm_pattern.py --keep     ...and keep the binary
    python3 panel/test/test_confirm_pattern.py --where    the cc and sources it found
    python3 panel/test/test_confirm_pattern.py --help     this text

Exits non-zero if the build fails or any check does.

@req HW-73 @req HW-106
"""

import sys

from lumilang_cc import harness, run

if __name__ == "__main__":
    packed = f"-I{harness.screens_dir()}"   # builtin_doc.c's builtin_docs.inc
    sys.exit(run("test_confirm_pattern", __doc__, cflags=[*harness.MONO_FLAGS, packed], records=True))   # MONO_FLAGS: the one-bit faces e-paper draws in
