#!/usr/bin/env python3
"""Build and run test_lumilang_algo.c: lumilang.c's own arithmetic, with LVGL faked.

    python3 panel/test/test_lumilang_algo.py            build and run
    python3 panel/test/test_lumilang_algo.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_algo.py --where    the cc and the sources
    python3 panel/test/test_lumilang_algo.py --help     this text

Exits non-zero if the build fails or any check does. `test_lumilang_algo.c`'s own
header says what the suite is for and where every number in it comes from;
`lvmock/lv_mock.h` says what the fake LVGL will and will not answer.

@req CAP-1
@req DEV-9

This is a plain-`cc` unit test like panel/test/test_gesture.c, and since FMT-2
it is one in the full sense: it needs nothing this repository does not hold.

It used to need cJSON, because lumilang.c parsed its document with it, and where
cJSON lives depends on the machine - a runner has it in a cache, a full lab has
it in a composed set's managed_components, an older toolchain had it inside
ESP-IDF - so this imported plugin/host/harness.py's answer rather than carrying
a second copy of that path. lumilang.c reads its document through
panel/main/luminode.c now, which is in the tree, so the dependency and the whole
resolution problem are gone. harness.py is still imported, for the compiler.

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
    # lumilang.c reads its document through luminode now (FMT-2), so the
    # parser and the two generated tables build with it.
    ROOT / "panel" / "main" / "luminode.c",
    ROOT / "panel" / "main" / "generated" / "lumilang_words.c",
    ROOT / "panel" / "main" / "generated" / "lumilang_value.c",
    # The real thing, not a stub: theme/lumilang_theme.c is portable C with no
    # LVGL in it, so lumilang_token() answers from the real UI-11 derivation.
    ROOT / "panel" / "main" / "theme" / "lumilang_theme.c",
    ROOT / "panel" / "main" / "theme" / "lumilang_motion.c",
    ROOT / "panel" / "main" / "theme" / "lumilang_route.c",
]

INCLUDES = [
    HERE / "lvmock",                  # lvgl.h, before anything else
    ROOT / "panel" / "main",
    ROOT / "plugin" / "host" / "shim",  # esp_err.h and esp_log.h, IDF's numbers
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

    out = Path(tempfile.mkdtemp(prefix="lumilangalgo-")) / "test_lumilang_algo"
    cmd = [harness.CC, *WARN, "-O1", "-o", str(out)]
    cmd += [f"-I{p}" for p in INCLUDES] + [f"-I{harness.jsmn_dir()}"]
    cmd += [str(s) for s in SOURCES] + ["-lm"]
    build = subprocess.run(cmd)
    if build.returncode:
        return build.returncode

    # the_document_goes_when_the_screen_does() reads mallinfo2(), which walks
    # the arena's bins and cannot see the per-thread tcache - so a chunk this
    # test has freed reads as still in use. Turning the cache off is what
    # makes that check measure the renderer instead of glibc; see the comment
    # above it. Ignored by any other libc, and nothing else here depends on
    # the allocator's shape.
    env = dict(os.environ, GLIBC_TUNABLES="glibc.malloc.tcache_count=0")
    run = subprocess.run([str(out)], env=env)
    if "--keep" in args:
        print(f"binary kept at {out}")
    elif out.exists():
        out.unlink()
        os.rmdir(out.parent)
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
