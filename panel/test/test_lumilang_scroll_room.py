#!/usr/bin/env python3
"""Build and run test_lumilang_scroll_room.c: a node written to scroll has room for its content on each axis, on the records build.

    python3 panel/test/test_lumilang_scroll_room.py            build and run
    python3 panel/test/test_lumilang_scroll_room.py --help     this text

A box scrolls as far as its taller child runs past its view; a row written to scroll both ways scrolls down as well as
across, and a patch that reads it again keeps it where it was on both axes; a child placed by `at` gives
no room and is no snap page. A sanitizer builds it: a page hidden under a finger that drags a record in it read the record
before the array, which only a sanitizer sees.

@req UI-5
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_scroll_room", __doc__, records=True,
                 cflags=["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-O0"]))   # @req CI-24, as test_lumilang_guard.py
