#!/usr/bin/env python3
"""Build and run test_shell_layers.c: the console strip and the FPS graph in their layers, on the records build.

    python3 panel/test/test_shell_layers.py            build and run
    python3 panel/test/test_shell_layers.py --where    the cc and sources it found
    python3 panel/test/test_shell_layers.py --help     this text

Exits non-zero if the build fails or any check does.

@req NET-3 @req UI-33
"""

import sys

from lumilang_cc import harness, run

if __name__ == "__main__":
    packed = f"-I{harness.screens_dir()}"   # builtin_doc.c's builtin_docs.inc
    sys.exit(run("test_shell_layers", __doc__, cflags=[packed], records=True))
