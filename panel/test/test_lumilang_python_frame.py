#!/usr/bin/env python3
"""Build and run test_lumilang_python_frame.c: an app's script wakes the renderer only when a handler is due or a frame
is drawn, on the records build over the real python capability (MicroPython's embed package, genembed.py).

    python3 panel/test/test_lumilang_python_frame.py            build and run
    python3 panel/test/test_lumilang_python_frame.py --keep     ...and keep the binary

@req PLG-182 @req PLG-130
"""

import sys

from lumilang_cc import ROOT, run

sys.path.insert(0, str(ROOT / "plugin" / "host"))
import harness  # noqa: E402  - the capability's sources as the firmware compiles them

if __name__ == "__main__":
    if {"-h", "--help"} & set(sys.argv[1:]):
        sys.exit(run("test_lumilang_python_frame", __doc__))
    sources, includes, link, own_flags = harness.python_real_parts()
    wraps = [flag for flag in link if flag.startswith("-Wl,")] + ["-Wl,--wrap=cap_python_tick", "-Wl,--wrap=cap_python_frame"]
    sys.exit(run("test_lumilang_python_frame", __doc__, cflags=["-DPANEL_PYTHON=1", *(f"-I{path}" for path in includes), *wraps],
                 records=True,   # MicroPython's headers leave parameters unused
                 extra=[(source, ["-Wno-unused-parameter", *own_flags.get(source, [])]) for source in sources]))
