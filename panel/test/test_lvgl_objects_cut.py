#!/usr/bin/env python3
"""test_lvgl_objects_cut - with the OBJECTS guard a call into LVGL's object system fails the link.

    python3 panel/test/test_lvgl_objects_cut.py

Links one lv_obj_create() call against harness.py's NO_OBJECTS LVGL, whose sources leave out the object system by
panel/main/CMakeLists.txt's LV_OBJECT_SOURCES and whose flags set LUMILANG_LV_NO_OBJECTS as the board build does: the link must fail on that symbol. The same
probe links against the host's own LVGL, which keeps its objects, and lv_init() alone links against both, so the failure is
the cut's and not the probe's. Exit 0 passed, 1 failed, 2 could not build.

@req CAP-8
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent.parent / "plugin" / "host"))
import harness  # noqa: E402

PROBES = {"object": "lv_obj_create(NULL);", "init": ""}


def linked(depth, probe):
    """(linked, the linker's words) for PROBES[probe] after lv_init() against the host LVGL built at `depth`."""
    lib = harness.build_lvgl(quiet=True, depth=depth)
    source = harness.BUILD / f"objects_cut_{probe}.c"
    source.write_text(f'#include "lvgl.h"\nint main(void)\n{{\n    lv_init();\n    {PROBES[probe]}\n    return 0;\n}}\n')
    built = subprocess.run([harness.CC, "-std=gnu17", "-w", *harness.lv_flags(depth), str(source), str(lib), *harness.LV_LINK_FLAGS, "-lm",
                            "-o", str(harness.BUILD / f"objects_cut_{probe}")], capture_output=True, text=True)
    return built.returncode == 0, built.stderr


def main():
    try:
        cut, words = linked(harness.NO_OBJECTS, "object")
        rows = [(not cut and "lv_obj_create" in words, "a call to lv_obj_create() fails the link with the OBJECTS guard"),
                (linked(harness.NO_OBJECTS, "init")[0], "lv_init() alone links with the OBJECTS guard"),
                (linked(None, "object")[0], "the same call links against the host LVGL, which keeps its objects")]
    except harness.Refused as refused:
        print(f"test_lvgl_objects_cut: could not build: {refused}", file=sys.stderr)
        return 2
    for ok, what in rows:
        print(f"{'ok  ' if ok else 'FAIL'}  {what}")
    return 0 if all(ok for ok, _ in rows) else 1


if __name__ == "__main__":
    sys.exit(main())
