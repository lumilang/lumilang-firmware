#!/usr/bin/env python3
"""Build and run test_lumilang_action.c: what a built widget carries, LVGL faked.

    python3 panel/test/test_lumilang_action.py            build and run
    python3 panel/test/test_lumilang_action.py --keep     ...and keep the binary
    python3 panel/test/test_lumilang_action.py --where    the cc and the sources
    python3 panel/test/test_lumilang_action.py --help     this text

Exits non-zero if the build fails or any check does. `test_lumilang_action.c`'s
own header says what the suite is for and where every assertion in it came
from; `lvmock/lv_mock.h` says what the fake LVGL will and will not answer.

@req UI-5
@req FMT-1

The third of three plain-`cc` suites against panel/test/lvmock/, and the same
shape as the two beside it on purpose - one `cc`, one process, no pytest, no
fixtures, well under a second. test_lumilang_algo.py asks what lumilang.c decides,
test_lumilang_dev3.py whether a state change patches instead of rebuilding, and
this one what the widgets a render produced actually CARRY: the verbs, the
`note` and the names a document's ids become.

Those readers - lumilang_node_verbs(), lumilang_node_hold_verb(), lumilang_node_note()
- had no caller in any test in this tree before this file. Their only
consumers are a tree dump and the checkers a tier above it, so a renderer that
hung the wrong string on the wrong widget presented as uicheck.py being wrong
about a screen.

harness.py is imported for the compiler and nothing else, as next door: lumilang.c
has read its document through panel/main/luminode.c since FMT-2, so there is no
cJSON to resolve and this builds anywhere `cc` does.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CC only; see the docstring

SOURCES = [
    HERE / "test_lumilang_action.c",
    HERE / "lvmock" / "lv_mock.c",
    HERE / "lvmock" / "lumilang_fonts_stub.c",
    HERE / "lvmock" / "esp_stub.c",
    ROOT / "panel" / "main" / "lumilang.c",
    # lumilang.c reads its document through luminode (FMT-2), so the parser and the
    # two generated tables build with it.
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
    HERE / "lvmock",                    # lvgl.h, before anything else
    ROOT / "panel" / "main",
    ROOT / "plugin" / "host" / "shim",  # esp_err.h and esp_log.h, IDF's numbers
]

WARN = ["-Wall", "-Wextra", "-Werror"]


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

    out = Path(tempfile.mkdtemp(prefix="lumilangaction-")) / "test_lumilang_action"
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
