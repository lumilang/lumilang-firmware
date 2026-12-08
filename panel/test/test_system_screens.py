#!/usr/bin/env python3
"""Build and run test_system_screens.c: no document or script writes into, covers or leaves its state on the host's own screens.

    python3 panel/test/test_system_screens.py           build and run
    python3 panel/test/test_system_screens.py --help    this text

lumilang.c is built with PANEL_PYTHON=1 over the python capability's host double, on the records build.

@req SEC-32
"""

import sys

from lumilang_cc import ROOT, harness, run

if __name__ == "__main__":
    flags = ["-DPANEL_PYTHON=1", f"-I{ROOT / 'plugin' / 'caps' / 'cap_python' / 'include'}", f"-I{harness.screens_dir()}"]
    sys.exit(run("test_system_screens", __doc__, cflags=flags, records=True))
