#!/usr/bin/env python3
"""Build and run test_lumilang_dev3.c: DEV-3 is still true, with LVGL faked.

    python3 panel/test/test_lumilang_dev3.py            build and run
    python3 panel/test/test_lumilang_dev3.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_dev3.py --where    the cc and cJSON it found
    python3 panel/test/test_lumilang_dev3.py --help     this text

Exits non-zero if the build fails or any check does.

DEV-3's second acceptance line - "updating a subject redraws only the widgets
bound to it" - was false in panel/ for as long as lumilang_render() has existed,
while DEV-3 sat at `status: done`. Nothing went red, because `reqtrace check`
verifies that a marker RESOLVES, not that an `accepts` line is MET. A
requirement being implemented once is not a requirement going away, and this is
the check that keeps this one true. `test_lumilang_dev3.c`'s header says what it
asserts and, as importantly, what it deliberately is not: there is no
instruction count in it. The figures live in ~/research/lumilang-fastpath.md.

@req DEV-3

Same shape and the same reasoning as test_lumilang_algo.py next to it: a plain
`cc` unit test that would be one line of CI like panel/test/test_gesture.c, but
for one thing - lumilang.c parses JSON, so it has to link cJSON, and where cJSON
lives depends on the machine. plugin/host/harness.py already resolves exactly
that in one place with the reasoning written down (PLAB-20), so this imports its
answer rather than carrying a second copy of a path that would go stale
silently.
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_dev3", __doc__))
