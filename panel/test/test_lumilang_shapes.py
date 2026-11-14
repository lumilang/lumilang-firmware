#!/usr/bin/env python3
"""Build and run test_lumilang_shapes.c: UI-59's `shapes` group on the records build.

    python3 panel/test/test_lumilang_shapes.py            build and run
    python3 panel/test/test_lumilang_shapes.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_shapes.py --where    the cc and sources it found
    python3 panel/test/test_lumilang_shapes.py --help     this text

Exits non-zero if the build fails or any check does.

@req UI-59
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    # the heap checks read lvglcmp's counting allocator (cmp_heap.c); a frame's rects through lv_draw_rect
    sys.exit(run("test_lumilang_shapes", __doc__, records=True,
                 cflags=["-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=strdup,--wrap=lv_draw_rect"]))
