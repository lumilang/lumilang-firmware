#!/usr/bin/env python3
"""Build and run test_lumilang_oom.c: a document whose build would cut into the
internal-RAM reserve is refused whole, the screen before it stays (DEV-24), on the records build.

    python3 panel/test/test_lumilang_oom.py            build and run
    python3 panel/test/test_lumilang_oom.py --where    the cc and the sources

@req DEV-24
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    # the modelled internal RAM is lvglcmp's counting allocator, wrapped at link time (no compile key: expr's lumilang.o)
    sys.exit(run("test_lumilang_oom", __doc__, cflags=[
        "-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=strdup"], records=True))
