#!/usr/bin/env python3
"""Build and run test_lumilang_input.c: a text field and the on-screen keyboard, on the records build.

    python3 panel/test/test_lumilang_input.py            build and run
    python3 panel/test/test_lumilang_input.py --help     this text

A tap opens the keyboard; keys type, a pin keeps its leading zero and reports it as text; a password shows
bullets, reports only as a secret and is wiped after enter; max-length refuses a key, min-length refuses
enter; a server value shows until someone types, cleaned of control characters; back closes the keyboard.

@req UI-106
@req UI-111
@req UI-107
"""
import sys

from lumilang_cc import run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_input", __doc__, records=True))
