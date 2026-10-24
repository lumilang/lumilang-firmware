#!/usr/bin/env python3
"""Build and run test_lumilang_expr.c: lumilang/engine/lumilang_expr.inc's compiler and
evaluator, with LVGL faked (it links against the whole lumilang.c amalgamation,
same as test_lumilang_algo.py, but never builds a widget).

    python3 panel/test/test_lumilang_expr.py            build and run
    python3 panel/test/test_lumilang_expr.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_expr.py --where    the cc and the sources
    python3 panel/test/test_lumilang_expr.py --help     this text

Exits non-zero if the build fails or any check does.

@req UI-42

Same shape as test_lumilang_algo.py in every way that matters here: one `cc`,
one process, no pytest, no fixtures - see that file's own docstring for why.
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    # The allocator wrapped: a compile refused at every allocation in turn must hold nothing after. @req DEV-21
    sys.exit(run("test_lumilang_expr", __doc__, cflags=["-DFEXPR_INT_TIER=1", "-DLUMILANG_TEST_HOOKS=1", "-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free"]))
