#!/usr/bin/env python3
"""test_lvgl_patches - panel/main/patches/lvgl/ applied to the host LVGL, and doing what it says.

    python3 panel/test/test_lvgl_patches.py

Builds test_lvgl_patches.c and test_lvgl_paths.c (UI-176: the blend and recolour paths a default image keeps, against goldens)
against harness.py's host LVGL (the patched build every host tier takes) and runs both. Exit 0 passed, 1 failed, 2 could not build.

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


def build(library, name):
    stem = name + "".join(f"_off-{flag.lower()}" for flag in harness.LV_FLAGS_OFF)   # variants of test_lvgl_flags.py build side by side
    program = harness.BUILD / stem
    objects, _ = harness.compile_all([(HERE / f"{name}.c", name)], [harness.OPT, "-std=gnu17", "-g", f"-I{HERE}"] + harness.lv_flags(harness.WITH_OBJECTS),
                                     harness.BUILD / f"obj-{stem}", name)
    harness.link(objects, program, extra=[str(library), f"-Wl,-rpath,{library.parent}"])
    return program


def main():
    printing = "--print" in sys.argv[1:]
    paths_only = printing or "--paths" in sys.argv[1:]
    try:
        library = harness.build_lvgl(quiet=True, depth=harness.WITH_OBJECTS)
        programs = [(build(library, name), arguments) for name, arguments in (("test_lvgl_patches", []), ("test_lvgl_paths", sys.argv[1:]))
                    if not paths_only or name == "test_lvgl_paths"]
    except harness.Refused as refused:
        print(f"test_lvgl_patches: could not build: {refused}", file=sys.stderr)
        return 2
    status = 0
    for program, arguments in programs:
        run = subprocess.run([str(program), *arguments], capture_output=True, text=True)
        print(run.stdout + run.stderr, end="")
        if run.returncode:
            print(f"FAIL  {program.name} exit {run.returncode}" + (" (an LVGL assert)" if run.returncode == -6 else ""))
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
