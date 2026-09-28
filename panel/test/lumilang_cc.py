"""Compile-and-run for the lumilang host tests, which differ only in their own
translation unit and are otherwise one cc line.

lumilang.c reads its document through luminode (FMT-2), so the parser and the two
generated tables build with it. theme/lumilang_theme.c is the real thing rather
than a stub: it is portable C with no LVGL in it, so lumilang_token() answers
from the real UI-11 derivation.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CC, lwjson_dir and mdi_dir only

MAIN = ROOT / "panel" / "main"

INCLUDES = [
    HERE / "lvmock",                    # lvgl.h, before anything else
    MAIN,
    ROOT / "plugin" / "host" / "shim",  # esp_err.h and esp_log.h, IDF's numbers
    ROOT / "panel" / "components" / "plug" / "include",
]

WARN = ["-Wall", "-Wextra", "-Werror"]


def sources(test_c):
    """The panel sources a lumilang host test links, ahead of its own `test_c`."""
    return [
        HERE / test_c,
        HERE / "lvmock" / "lv_mock.c",
        HERE / "lvmock" / "lumilang_fonts_stub.c",
        HERE / "lvmock" / "esp_stub.c",
        MAIN / "lumilang.c",
        MAIN / "luminode.c",
        MAIN / "luminode_merge.c",
        MAIN / "plug_doc.c",
        MAIN / "generated" / "lumilang_words.c",
        MAIN / "generated" / "lumilang_value.c",
        MAIN / "theme" / "lumilang_theme.c",
        MAIN / "theme" / "lumilang_motion.c",
        MAIN / "theme" / "lumilang_route.c",
    ]


def run(name, doc, env=None, cflags=()):
    """Build `name`.c with the panel and run it; `env` overlays the child's,
    `cflags` are added to the compile line."""
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(doc)
        return 0

    srcs = sources(f"{name}.c")
    if "--where" in args:
        print(f"cc     {harness.CC}")
        for s in srcs:
            print(f"src    {s}")
        return 0

    out = Path(tempfile.mkdtemp(prefix=f"{name}-")) / name
    cmd = [harness.CC, *WARN, *cflags, "-O1", "-o", str(out)]
    cmd += [f"-I{p}" for p in INCLUDES] + [f"-I{harness.lwjson_dir()}", f"-I{harness.mdi_dir()}"]
    cmd += [str(s) for s in srcs] + ["-lm"]
    build = subprocess.run(cmd)
    if build.returncode:
        return build.returncode

    proc = subprocess.run([str(out)], env=dict(os.environ, **(env or {})))
    if "--keep" in args:
        print(f"binary kept at {out}")
    elif out.exists():
        out.unlink()
        os.rmdir(out.parent)
    return proc.returncode
