#!/usr/bin/env python3
"""Build and run test_lumilang_dev3.c: DEV-3 is still true, on the records build.

    python3 panel/test/test_lumilang_dev3.py            build and run
    python3 panel/test/test_lumilang_dev3.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_dev3.py --where    the cc and sources it found
    python3 panel/test/test_lumilang_dev3.py --help     this text

Exits non-zero if the build fails or any check does. LUMILANG_WAITING=1 also runs the
claim that waits on a records gap (an `each` growing in place builds the screen).

DEV-3's second acceptance line - "updating a subject redraws only the widgets
bound to it" - was false in panel/ for as long as lumilang_load() has existed,
while DEV-3 sat at `status: done`. Nothing went red, because `reqtrace check`
verifies that a marker RESOLVES, not that an `accepts` line is MET. This is
the check that keeps it true: whether a screen was built, and what the glass
reads afterwards. There is no instruction count in it.

@req DEV-3
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    # the closed-layer checks read lvglcmp's counting allocator (cmp_heap.c), which needs the allocator wrapped at link time
    sys.exit(run("test_lumilang_dev3", __doc__, cflags=["-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=strdup"],
                 records=True))
