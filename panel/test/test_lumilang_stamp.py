#!/usr/bin/env python3
"""Build and run test_lumilang_stamp.c: the stamp rule for a document's `shared` keys (PRO-7), on the records build.

    python3 panel/test/test_lumilang_stamp.py            build and run
    python3 panel/test/test_lumilang_stamp.py --keep     ...and keep the binary

A change of a shared key carries an origin and a counter; the newest wins per key, a late message is dropped,
a remote change replaces a local value even when the server's value did not change.

@req PRO-7
"""

import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_stamp", __doc__, records=True))
