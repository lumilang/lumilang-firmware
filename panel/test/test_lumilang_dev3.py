#!/usr/bin/env python3
"""Build and run test_lumilang_dev3.c: DEV-3 is still true, with LVGL faked.

    python3 panel/test/test_lumilang_dev3.py            build and run
    python3 panel/test/test_lumilang_dev3.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_dev3.py --where    the cc and cJSON it found
    python3 panel/test/test_lumilang_dev3.py --help     this text

Exits non-zero if the build fails or any check does.

DEV-3's second acceptance line - "updating a subject redraws only the widgets
bound to it" - was false in panel/ for as long as lumilang_render() has existed,
while DEV-3 sat at `status: done`. Nothing went red, because `reqtrace check`
verifies that a marker RESOLVES, not that an `accepts` line is MET. A
requirement being implemented once is not a requirement going away, and this is
the check that keeps this one true. `test_lumilang_dev3.c`'s header says what it
asserts and, as importantly, what it deliberately is not: there is no
instruction count in it. The figures live in ~/research/lumilang-fastpath.md.

@req DEV-3

Same shape and the same reasoning as test_lumilang_algo.py next to it: a plain
`cc` unit test that would be one line of CI like panel/test/test_gesture.c, but
for one thing - lumilang.c parses JSON, so it has to link cJSON, and where cJSON
lives depends on the machine. plugin/host/harness.py already resolves exactly
that in one place with the reasoning written down (PLAB-20), so this imports its
answer rather than carrying a second copy of a path that would go stale
silently.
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
    HERE / "test_lumilang_dev3.c",
    HERE / "lvmock" / "lv_mock.c",
    HERE / "lvmock" / "lumilang_fonts_stub.c",
    HERE / "lvmock" / "esp_stub.c",
    ROOT / "panel" / "main" / "lumilang.c",
    # lumilang.c reads its document through luminode now (FMT-2), so the
    # parser and the two generated tables build with it.
    ROOT / "panel" / "main" / "luminode.c",
    ROOT / "panel" / "main" / "generated" / "lumilang_words.c",
    ROOT / "panel" / "main" / "generated" / "lumilang_value.c",
    ROOT / "panel" / "main" / "theme" / "lumilang_theme.c",
    ROOT / "panel" / "main" / "theme" / "lumilang_motion.c",
    ROOT / "panel" / "main" / "theme" / "lumilang_route.c",
]

INCLUDES = [
    HERE / "lvmock",                  # lvgl.h, before anything else
    ROOT / "panel" / "main",
    ROOT / "plugin" / "host" / "shim",  # esp_err.h and esp_log.h, IDF's numbers
    HERE,                             # lvmock/lv_mock.h, by that path
]

WARN = ["-Wall", "-Wextra", "-Werror"]


# No cJSON here any more, and that is the point of FMT-2 landing.
#
# lumilang.c used to parse its document with cJSON, so this test - which is about
# lumilang.c's own arithmetic and has never had an opinion about JSON - could not
# be built in a lab that had not composed a plugin set, because that is what
# fetches espressif/cjson. It reads its document through panel/main/luminode.c
# now, which is in this tree, so the test builds anywhere `cc` does. The
# escape hatch this file used to document ($CJSON_DIR, which CI's os-e2e job
# sets) is no longer needed by this test; cJSON is still in the image for
# panel_ota.c and the rest, so the variable still means something elsewhere.


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    if "--where" in args:
        print(f"cc     {harness.CC}")
        for s in SOURCES:
            print(f"src    {s}")
        return 0

    out = Path(tempfile.mkdtemp(prefix="lumilangdev3-")) / "test_lumilang_dev3"
    cmd = [harness.CC, *WARN, "-O1", "-o", str(out)]
    cmd += [f"-I{p}" for p in INCLUDES] + [f"-I{harness.jsmn_dir()}"]
    cmd += [str(s) for s in SOURCES] + ["-lm"]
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
