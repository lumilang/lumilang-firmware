#!/usr/bin/env python3
"""Build and run test_lumilang_python_caps.c: the python capability is announced once it is up, on the records build.

    python3 panel/test/test_lumilang_python_caps.py            build and run
    python3 panel/test/test_lumilang_python_caps.py --keep     ...and keep the binary

lumilang.c is built with PANEL_PYTHON=1 over the capability's double (plugin/host/fakes/fake_cap_python.c).

@req PLG-102
"""

import sys

from lumilang_cc import ROOT, run

if __name__ == "__main__":
    sys.exit(run("test_lumilang_python_caps", __doc__,
                 cflags=["-DPANEL_PYTHON=1", f"-I{ROOT / 'plugin' / 'caps' / 'cap_python' / 'include'}"], records=True))
