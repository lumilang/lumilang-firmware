#!/usr/bin/env python3
"""Build the two arms of the lumilang-vs-raw-LVGL comparison.

    python3 panel/test/lvglcmp/build.py <outdir> [variant ...]

Two binaries, never one:

    cmp.lumilang.<variant>   panel/main/lumilang.c + the theme + cJSON + a document
    cmp.raw.<variant>     the same screens as lv_*() calls, and nothing else

They are separate executables because half the question is what each arm
costs in .bss, .data and .text, and a single binary carrying both arms cannot
answer that - the linker would charge one image for both.

Both link the SAME real LVGL: the shared object plugin/host/harness.py builds
out of panel/managed_components/lvgl__lvgl, configured from the target's own
CONFIG_LV_* block (plugin/host/lv_target_config.h). Never panel/test/lvmock:
that fixture fakes away 93% of a render, and a comparison of two renderers
against a fake renderer is not a comparison of anything.

Variants:

  os     -Os, what panel/sdkconfig.qemu builds the firmware at. This is the
         binary the instruction counts and the section sizes come off, because
         it is the code shape the panel runs.
  attr   -O1 -fno-inline -g. lumilang.c is mostly `static` and -Os inlines it all
         away, which makes attribution impossible. This is the binary gdb and
         callgrind's call graph are pointed at.
"""
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent.parent
MAIN = ROOT / "panel" / "main"
THEME = MAIN / "theme"
HOST = ROOT / "plugin" / "host"
sys.path.insert(0, str(HOST))

import harness  # noqa: E402

# Everything that is neither arm. Both binaries carry all of it, identically,
# so nothing here can move a figure between the arms.
COMMON = [
    HERE / "cmp_main.c",
    HERE / "cmp_stub.c",
    HERE / "cmp_tree.c",
    HERE / "cmp_heap.c",
    HOST / "render" / "png_write.c",
]

# What makes the peak-heap figure exact rather than sampled. Every allocation
# in the objects this binary links goes through cmp_heap.c's counters; LVGL is
# a shared object and is deliberately outside that boundary, because its pool
# is lv_mem_monitor()'s question and counting it here would add a constant to
# every arm. See cmp_heap.c.
WRAPS = ["-Wl,--wrap=malloc", "-Wl,--wrap=free", "-Wl,--wrap=realloc",
         "-Wl,--wrap=calloc", "-Wl,--wrap=strdup"]

# The faces. The lumilang arm links lumilang_fonts.c, which names all eight so that
# font_role() can answer any role a document asks for; the raw arm names the
# three its screens use and links those tables only. That difference is a
# result, not an accounting choice - see the report.
LUMILANG_FONTS = [THEME / "lumilang_fonts.c"] + [
    THEME / f"{n}.c" for n in (
        "hearth_display_62", "hearth_numeral_44", "hearth_title_22",
        "hearth_body_17", "hearth_label_14", "hearth_caption_12",
        "icons_regular_24", "icons_fill_24")
]
RAW_FONTS = [THEME / f"{n}.c" for n in
             ("hearth_title_22", "hearth_body_17", "hearth_label_14")]

# A third arm, when one is pointed at. `lumilang-fastpath` patches the widgets a
# state change moved instead of rebuilding the tree; it is not on `main` and
# has no PR, so it cannot be a path in this tree. $LUMILANG_FASTPATH_DIR is a
# directory holding that branch's lumilang.c and lumilang.h - the same two files
# `main` has, from a different commit - and naming it builds the arm. The
# report says which sha it was taken from; nothing is vendored here.
FASTPATH = os.environ.get("LUMILANG_FASTPATH_DIR")

ARMS = {
    "lumilang": lambda cj: [HERE / "arm_lumilang.c", MAIN / "lumilang.c",
                         THEME / "lumilang_theme.c", cj / "cJSON.c"] + LUMILANG_FONTS,
    "raw":   lambda cj: [HERE / "arm_raw.c"] + RAW_FONTS,
}
if FASTPATH:
    ARMS["fastpath"] = (lambda cj: [HERE / "arm_lumilang.c",
                                    Path(FASTPATH) / "lumilang.c",
                                    THEME / "lumilang_theme.c", cj / "cJSON.c"]
                        + LUMILANG_FONTS)

VARIANTS = {
    "os":   ["-Os"],
    "attr": ["-O1", "-fno-inline", "-g"],
}

WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-format-truncation"]


def includes(cj, arm=None):
    # The fastpath arm's own lumilang.h comes first, because it documents a
    # different contract for lumilang_render() - a state-only change may not
    # build a screen at all - and compiling that arm against `main`'s header
    # would be describing one program with another's declarations.
    head = [Path(FASTPATH)] if (arm == "fastpath" and FASTPATH) else []
    return head + [HERE, MAIN, THEME, HOST / "shim", HOST / "render", cj]


class Mocked(SystemExit):
    """The one thing this harness may never do."""


MOCK_REFUSAL = """
lvglcmp refuses to run against panel/test/lvmock.

The mock is a unit-test fixture: it charges a flat 256 bytes a widget, does no
layout and does no rasterisation, which is about 93% of a real render. A share
measured against it has a denominator that does not exist on the product -
measured on the same code with the same input, cJSON's lookups are 3.3% of a
render against real LVGL and 28.5% against the mock, at the same absolute cost.
One of those numbers sends the next person to the wrong file with a citation.

This harness produces numbers, so it links real LVGL or it does not run.
"""


def refuse_the_mock(paths, binary=None):
    """Refuse, loudly, if anything about this build is the fake LVGL.

    Two halves, because either alone is defeatable by accident: no path on the
    compile line may be under a `lvmock` directory, and the linked binary may
    not define the mock's own control surface (`lvmock_boot` and friends).
    cmp_main.c carries the third half - a compile-time #error when the header
    that got included is not real LVGL's.
    """
    for p in paths:
        if "lvmock" in str(p):
            raise Mocked(MOCK_REFUSAL + f"\n  refused: {p}\n")
    if binary is None:
        return
    out = subprocess.run(["nm", "-C", str(binary)], capture_output=True,
                         text=True).stdout
    bad = [ln for ln in out.splitlines() if "lvmock_" in ln]
    if bad:
        raise Mocked(MOCK_REFUSAL +
                     f"\n  refused: {binary} defines {bad[0].split()[-1]}\n")


def build(arm, variant, outdir, cj, lib):
    srcs = COMMON + ARMS[arm](cj)
    objdir = outdir / f"obj.{arm}.{variant}"
    objdir.mkdir(parents=True, exist_ok=True)
    incs = includes(cj, arm)
    refuse_the_mock(list(srcs) + incs + [harness.LVGL])
    flags = (VARIANTS[variant] + ["-std=gnu17"] + WARN +
             [f"-I{p}" for p in incs] + harness.lv_flags())
    objs = []
    for s in srcs:
        o = objdir / (s.stem + ".o")
        r = subprocess.run([harness.CC] + flags + ["-c", str(s), "-o", str(o)])
        if r.returncode:
            sys.exit(f"{arm}/{variant}: {s.name} did not compile")
        objs.append(str(o))
    out = outdir / f"cmp.{arm}.{variant}"
    r = subprocess.run([harness.CC] + VARIANTS[variant] + ["-o", str(out)] +
                       objs + WRAPS + [str(lib), "-lm", "-pthread",
                                       f"-Wl,-rpath,{lib.parent}"])
    if r.returncode:
        sys.exit(f"{arm}/{variant}: link failed")
    refuse_the_mock([], out)
    print(f"built {out}  (real LVGL)")
    return out


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    outdir = Path(sys.argv[1])
    outdir.mkdir(parents=True, exist_ok=True)
    want = sys.argv[2:] or list(VARIANTS)
    cj = Path(harness.CJSON)
    if not (cj / "cJSON.c").exists():
        sys.exit(f"cJSON is not where harness.py resolves it ({cj}); "
                 f"set $CJSON_DIR")
    lib = harness.build_lvgl(quiet=True)
    print(f"cc     {harness.CC}")
    print(f"cJSON  {cj}")
    print(f"lvgl   {lib}")
    for v in want:
        for arm in ARMS:
            build(arm, v, outdir, cj, lib)
    return 0


if __name__ == "__main__":
    sys.exit(main())
