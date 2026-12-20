#!/usr/bin/env python3
"""test_lvgl_patches - panel/main/patches/lvgl/ applied to the host LVGL, and doing what it says.

    python3 panel/test/test_lvgl_patches.py

Builds test_lvgl_patches.c and test_lvgl_paths.c (UI-176: the blend and recolour paths a default image keeps, against goldens)
against harness.py's host LVGL with objects, and test_lvgl_patches.c again with TEST_LVGL_UNREAD (patch 0037, held to the engine's own
picture formats) against the one every LumiLang host tier takes, and runs them. Exit 0 passed, 1 failed, 2 could not build.

    python3 panel/test/test_lvgl_patches.py --print     # only test_lvgl_paths: write its goldens table to stdout
    PANEL_LVGL_PROFILE=size-floor python3 panel/test/test_lvgl_patches.py   # LVGL as the size-floor profile builds it: every path of test_lvgl_paths fails
    python3 panel/test/test_lvgl_patches.py --paths     # only test_lvgl_paths (test_lvgl_flags.py)

@req CAP-1 @req REG-7 @req MEA-8 @req UI-171 @req UI-176 @req UI-180
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent.parent / "plugin" / "host"))
import harness  # noqa: E402


def build(library, name, unread=False):
    stem = name + ("_unread" if unread else "") + "".join(f"_off-{flag.lower()}" for flag in harness.LV_FLAGS_OFF)   # variants of test_lvgl_flags.py build side by side
    program = harness.BUILD / stem
    objects, _ = harness.compile_all([(HERE / f"{name}.c", name)], [harness.OPT, "-std=gnu17", "-g", f"-I{HERE}", f"-I{harness.ENGINE}"] + (["-DTEST_LVGL_UNREAD=1"] if unread else []) + harness.lv_flags(None if unread else harness.WITH_OBJECTS),
                                     harness.BUILD / f"obj-{stem}", name)
    harness.link(objects, program, extra=[str(library), f"-Wl,-rpath,{library.parent}"])
    return program


HEADER = HERE.parent / "main" / "lvhook" / "color_fill_rgb565.h"
PRELUDE = ("#include <stdbool.h>\n#include <stdint.h>\ntypedef uint8_t lv_opa_t;\n#define LV_OPA_MAX 253\n"
           "static inline uint16_t lv_color_swap_16(uint16_t c) { return (uint16_t) (c >> 8 | c << 8); }\n")
ESP32S3_FLAGS = ["-DCONFIG_IDF_TARGET_ESP32S3=1", "-DLV_DRAW_SW_ASM_CUSTOM=255", "-DLV_USE_DRAW_SW_ASM=255"]


def hook_order():
    """color_fill_rgb565.h on an S3 build refuses to compile before lv_blend_pie.h has defined its vector hook, so a
    caller (lumilang.c) cannot lose the vectors to an include order; with the hook defined first it compiles."""
    def compiles(flags, prelude):
        source = prelude + f'#include "{HEADER}"\n'
        run = subprocess.run(["cc", "-fsyntax-only", "-x", "c", "-", *flags], input=source, capture_output=True, text=True)
        return run.returncode == 0, run.stderr
    alone, said = compiles(ESP32S3_FLAGS, PRELUDE)
    hooked, _ = compiles(ESP32S3_FLAGS, PRELUDE + "#define LV_DRAW_SW_COLOR_FILL_RGB565(p, w, h, s, c, o, a) false\n")
    host, _ = compiles([], PRELUDE)
    ok = not alone and "vector hook" in said and hooked and host
    print(f"{'ok  ' if ok else 'FAIL'}  the shared fill on S3 needs the vector hook defined first (refused alone: {not alone}, "
          f"compiles after it: {hooked}, host compiles: {host})")
    return 0 if ok else 1


def main():
    printing = "--print" in sys.argv[1:]
    paths_only = printing or "--paths" in sys.argv[1:]
    try:
        library = harness.build_lvgl(quiet=True, depth=harness.WITH_OBJECTS)
        programs = [(build(library, name), arguments) for name, arguments in (("test_lvgl_patches", []), ("test_lvgl_paths", sys.argv[1:]))
                    if not paths_only or name == "test_lvgl_paths"]
        if not paths_only:
            programs.append((build(harness.build_lvgl(quiet=True), "test_lvgl_patches", unread=True), []))
    except harness.Refused as refused:
        print(f"test_lvgl_patches: could not build: {refused}", file=sys.stderr)
        return 2
    status = 0 if paths_only else hook_order()
    for program, arguments in programs:
        run = subprocess.run([str(program), *arguments], capture_output=True, text=True)
        print(run.stdout + run.stderr, end="")
        if run.returncode:
            print(f"FAIL  {program.name} exit {run.returncode}" + (" (an LVGL assert)" if run.returncode == -6 else ""))
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
