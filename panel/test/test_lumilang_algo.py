#!/usr/bin/env python3
"""Build and run test_lumilang_algo.c: lumilang.c's own arithmetic, with LVGL faked.

    python3 panel/test/test_lumilang_algo.py            build and run
    python3 panel/test/test_lumilang_algo.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_algo.py --where    the cc and the sources
    python3 panel/test/test_lumilang_algo.py --help     this text

Exits non-zero if the build fails or any check does. `test_lumilang_algo.c`'s own
header says what the suite is for and where every number in it comes from;
`lvmock/lv_mock.h` says what the fake LVGL will and will not answer.

@req CAP-1
@req DEV-9

This is a plain-`cc` unit test like panel/test/test_gesture.c, and since FMT-2
it is one in the full sense: it needs nothing this repository does not hold.

It used to need cJSON, because lumilang.c parsed its document with it, and where
cJSON lives depends on the machine - a runner has it in a cache, a full lab has
it in a composed set's managed_components, an older toolchain had it inside
ESP-IDF - so this imported plugin/host/harness.py's answer rather than carrying
a second copy of that path. lumilang.c reads its document through
panel/main/luminode.c now, which is in the tree, so the dependency and the whole
resolution problem are gone. harness.py is still imported, for the compiler.

Everything else is deliberately plain: no pytest, no fixtures, one `cc` and one
process, well under a second.
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    # the_document_goes_when_the_screen_does() reads mallinfo2(), which walks
    # the arena's bins and cannot see the per-thread tcache - so a chunk this
    # test has freed reads as still in use. Turning the cache off is what makes
    # that check measure the renderer instead of glibc. Ignored by any other
    # libc, and nothing else here depends on the allocator's shape.
    sys.exit(run("test_lumilang_algo", __doc__,
                  env={"GLIBC_TUNABLES": "glibc.malloc.tcache_count=0"}))
