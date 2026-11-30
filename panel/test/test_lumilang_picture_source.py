#!/usr/bin/env python3
"""Build and run test_lumilang_picture_source.c: the pictures a tree holds, on the records build.

    python3 panel/test/test_lumilang_picture_source.py            build and run
    python3 panel/test/test_lumilang_picture_source.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_picture_source.py --help     this text

An inline picture or a fetched frame patched to a built-in, to a name with no picture, to a link or to another picture
reads as a build of the new state does; so do a fetch that ends after its frame went and one that fails. A header that
would be read past its bytes, a second borrower of a frame and a mask too large to size are refused. A sanitizer
builds it: a fade drew a picture already freed, which only a sanitizer sees.

@req UI-60
@req PLG-95
@req UI-94
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_picture_source", __doc__, records=True,
                 cflags=["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-O0"]))   # @req CI-24, as test_lumilang_guard.py
