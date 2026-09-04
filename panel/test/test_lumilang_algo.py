#!/usr/bin/env python3
"""Build and run test_lumilang_algo.c: lumilang.c's own arithmetic, with LVGL faked.

    python3 panel/test/test_lumilang_algo.py            build and run
    python3 panel/test/test_lumilang_algo.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_algo.py --where    the cc and cJSON it found
    python3 panel/test/test_lumilang_algo.py --help     this text

Exits non-zero if the build fails or any check does. `test_lumilang_algo.c`'s own
header says what the suite is for and where every number in it comes from;
`lvmock/lv_mock.h` says what the fake LVGL will and will not answer.

@req CAP-1
@req DEV-9

This is a plain-`cc` unit test like panel/test/test_gesture.c and it would be
one line of CI like those, but for one thing: lumilang.c parses JSON, so the test
has to link cJSON, and where cJSON lives depends on the machine. A runner has
it in a cache, a full lab has it in a composed set's managed_components, an
older toolchain had it inside ESP-IDF. plugin/host/harness.py already resolves
exactly that, in one place, with the reasoning written down (PLAB-20), so this
imports its answer rather than carrying a second copy of it - a second copy of
a path is a path that goes stale silently, which is how the host tier came to
be quietly unavailable in every v6.1 lab.

Everything else is deliberately plain: no pytest, no fixtures, one `cc` and one
process, well under a second.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CJSON and CC only; see the docstring

SOURCES = [
    HERE / "test_lumilang_algo.c",
    HERE / "lvmock" / "lv_mock.c",
    HERE / "lvmock" / "lumilang_fonts_stub.c",
    HERE / "lvmock" / "esp_stub.c",
    ROOT / "panel" / "main" / "lumilang.c",
    # The real thing, not a stub: theme/lumilang_theme.c is portable C with no
    # LVGL in it, so lumilang_token() answers from the real UI-11 derivation.
    ROOT / "panel" / "main" / "theme" / "lumilang_theme.c",
]

INCLUDES = [
    HERE / "lvmock",                  # lvgl.h, before anything else
    ROOT / "panel" / "main",
    ROOT / "plugin" / "host" / "shim",  # esp_err.h and esp_log.h, IDF's numbers
]

WARN = ["-Wall", "-Wextra", "-Werror"]


def cjson():
    c = Path(harness.CJSON)
    if (c / "cJSON.c").exists():
        return c
    sys.exit(
        f"cJSON is not where harness.py resolves it ({c}).\n"
        "lumilang.c parses JSON, so this test cannot be built without it. Either\n"
        "compose a plugin set in this lab (which fetches espressif/cjson into\n"
        "panel/managed_components/), or point $CJSON_DIR at a checkout of\n"
        "DaveGamble/cJSON at the tag panel/main/idf_component.yml pins -\n"
        "the same escape hatch $LVGL_DIR is, and what CI's os-e2e job sets."
    )


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    cj = cjson()
    if "--where" in args:
        print(f"cc     {harness.CC}")
        print(f"cJSON  {cj}")
        for s in SOURCES:
            print(f"src    {s}")
        return 0

    out = Path(tempfile.mkdtemp(prefix="lumilangalgo-")) / "test_lumilang_algo"
    cmd = [harness.CC, *WARN, "-O1", "-o", str(out)]
    cmd += [f"-I{p}" for p in INCLUDES] + [f"-I{cj}"]
    cmd += [str(s) for s in SOURCES] + [str(cj / "cJSON.c"), "-lm"]
    build = subprocess.run(cmd)
    if build.returncode:
        return build.returncode

    run = subprocess.run([str(out)])
    if "--keep" in args:
        print(f"binary kept at {out}")
    elif out.exists():
        out.unlink()
        os.rmdir(out.parent)
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
