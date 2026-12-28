#!/usr/bin/env python3
"""Build the three arms of the lvglcmp suite.

    python3 panel/test/lvglcmp/build.py <outdir> [variant ...]

One binary an arm, never one for all:

    cmp.lumilang.<variant>   lumilang/engine/lumilang.c + luminode + the theme + a document
    cmp.lvgl.<variant>       the same screens in C, one object a part (arm_lvgl.c, versus/screens/screens.c, widgets_native.c)
    cmp.own.<variant>        the same with LVGL's widgets that draw many parts as one object (versus/screens/screens_own.c)

They are separate executables because half the question is what each arm
costs in .bss, .data and .text, and a single binary carrying both arms cannot
answer that - the linker would charge one image for both.

All link the SAME real LVGL: the shared object plugin/host/harness.py builds
out of panel/managed_components/lvgl__lvgl, configured from the target's own
CONFIG_LV_* block (plugin/host/lv_target_config.h) with lv_scale and lv_line on
and LVGL patch 0015 over it (harness.SCALE_REFERENCE): the firmware links neither
since UI-124, and the LVGL arm's scale screens are what it drew. LumiLang's own code
never calls either, so no figure of the lumilang arm moves. It is built -Os and as
a product builds it (no asserts), and every arm links the same font tables, which
same_fonts() reads out of the binaries. Never panel/test/lvmock:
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
import argparse
import collections
import os
import re
import subprocess
import sys
import tarfile
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent.parent
MAIN = ROOT / "panel" / "main"
ENGINE = ROOT / "lumilang" / "engine"
THEME = ENGINE / "theme"
HOST = ROOT / "plugin" / "host"
sys.path.insert(0, str(HOST))

os.environ["LUMILANG_PIXEL_METER"] = "0"   # @req MEA-8: what this measures or ships is a board's code, without the pixel meter
# @req MEA-25. The settings the comparison page builds with (versus/versus.py, which sets them itself before this import):
os.environ.setdefault("HOST_OPT", "-Os")             # LVGL at the arms' level, not the harness's -O1
os.environ.setdefault("LVGLCMP_PRODUCT", "1")        # LVGL as a product builds it: no asserts, no sample texts
os.environ.setdefault("LVGLCMP_POOL_FACTOR", "4")    # 64-bit pointers fill the board's pool with rows a board still holds
import harness  # noqa: E402

# Everything that is neither arm. Both binaries carry all of it, identically,
# so nothing here can move a figure between the arms.
COMMON = [
    HERE / "cmp_main.c",
    HERE / "cmp_stub.c",
    HERE / "cmp_tree.c",
    HERE / "cmp_heap.c",
    HERE / "touch_pointer.c",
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
        "icons_regular_24", "icons_fill_24",
        # lumilang_fonts.c's default 1-bit row (UI-96)
        "mono_d_display_64", "mono_d_numeral_32", "mono_d_title_22", "mono_d_body_18",
        "mono_d_label_14", "mono_d_caption_12")
]
FONT_TABLES = LUMILANG_FONTS[1:]   # the faces alone: lumilang_fonts.c is the engine's choice among them
RAW_FONTS = [THEME / f"{n}.c" for n in
             ("hearth_title_22", "hearth_body_17", "hearth_label_14")]

# A third arm, when one is pointed at. `lumilang-fastpath` patches the widgets a
# state change moved instead of rebuilding the tree; it is not on `main` and
# has no PR, so it cannot be a path in this tree. $LUMILANG_FASTPATH_DIR is a
# directory holding that branch's lumilang.c and lumilang.h - the same two files
# `main` has, from a different commit - and naming it builds the arm. The
# report says which sha it was taken from; nothing is vendored here.
FASTPATH = os.environ.get("LUMILANG_FASTPATH_DIR")

# lumilang.c reads its document through luminode (FMT-2), so the arm links the parser
# and the two generated tables - and no longer links cJSON at all.
#
# Dropping cJSON from this arm moves `section/lumilang/text`, so say why it is the
# right figure rather than a flattering one. What this arm measures is what
# lumilang costs, and lumilang does not call cJSON any more: leaving 30 KB of
# unreachable library in the account would make every `.text` comparison here
# a comparison of the wrong thing. The FIRMWARE still links cJSON, for
# panel_ota.c, panel_ota_mqtt.c, plugin_manager.c and samsung_proto.c, so
# there is no flash saving on the board - that is a separate figure, taken
# from a real esp32s3 link, and it is in the PR that made this change.
#
# A `fastpath` arm is an older checkout by construction, so it keeps cJSON and
# takes luminode only if that checkout has it.
def _luminode(d):
    d = Path(d)
    return [d / "luminode.c", d / "luminode_merge.c", d / "generated" / "lumilang_words.c",
            d / "generated" / "lumilang_value.c", ROOT / "lumilang" / "ports" / "host" / "lumilang_port_host.c"]


SCREENS = HERE / "versus" / "screens"   # the clock, keypad and list in C, one copy for this suite and the comparison page


def _lvgl_screens(screens):
    # the long lists' rich row shows the icon LumiLang's does, from the same table
    return [HERE / "arm_lvgl.c", SCREENS / screens, HERE / "widgets_native.c", MAIN / "images" / "icons_compiled.c"] + FONT_TABLES


ARMS = {
    "lumilang": lambda cjson: [HERE / "arm_lumilang.c", HERE / "widgets_lumilang.c", ENGINE / "lumilang.c", ENGINE / "lumilang_dump.c",   # the records engine calls the dump
                         THEME / "lumilang_theme.c", THEME / "lumilang_motion.c", THEME / "lumilang_route.c",
                         MAIN / "images" / "icons_compiled.c"]
                        + _luminode(ENGINE) + [harness.lwjson_source()] + LUMILANG_FONTS,
    # LVGL one object per part, and LVGL's widgets that draw many parts as one object; both link the faces LumiLang links
    "lvgl": lambda cjson: _lvgl_screens("screens.c"),
    "own": lambda cjson: _lvgl_screens("screens_own.c"),
}
DEFINES = {"own": ["-DCMP_OWN=1"]}
if FASTPATH:
    ARMS["fastpath"] = (lambda cj: [HERE / "arm_lumilang.c",
                                    Path(FASTPATH) / "lumilang.c",
                                    THEME / "lumilang_theme.c", THEME / "lumilang_motion.c", THEME / "lumilang_route.c",
                                    cj / "cJSON.c"]
                        + ([f for f in _luminode(FASTPATH) if f.exists()])
                        + LUMILANG_FONTS)

VARIANTS = {
    "os":   ["-Os"],
    "attr": ["-O1", "-fno-inline", "-g"],
}

WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-format-truncation"]


def font_tables(binary, names):
    """{(symbol, size)} of the font objects' symbols as `binary` holds them."""
    listed = subprocess.run(["nm", "-S", "--defined-only", str(binary)], capture_output=True, text=True, check=True).stdout
    return collections.Counter((parts[3].split(".")[0], int(parts[1], 16)) for parts in (line.split() for line in listed.splitlines())
                               if len(parts) == 4 and parts[3].split(".")[0] in names)


def same_fonts(outdir, variant, arms):
    """Every binary holds the same faces with the same glyph tables, read from the binaries; the run stops where they differ.
    @req MEA-25"""
    names = set()
    for source in FONT_TABLES:
        listed = subprocess.run(["nm", "--defined-only", str(outdir / f"obj.{arms[0]}.{variant}" / f"{source.stem}.o")],
                                capture_output=True, text=True, check=True).stdout
        names |= {line.split()[-1].split(".")[0] for line in listed.splitlines()}
    held = {arm: font_tables(outdir / f"cmp.{arm}.{variant}", names) for arm in arms}
    for arm, found in held.items():
        if found != held[arms[0]] or not found:
            apart = sorted((held[arms[0]] - found) + (found - held[arms[0]]))
            sys.exit(f"the {arm} and {arms[0]} binaries link different font tables: {apart[:10]}")
    print(f"fonts  {len(held[arms[0]])} symbols, {sum(size * n for (_, size), n in held[arms[0]].items()):,} bytes, the same in {', '.join(arms)}")


def includes(cj, arm=None):
    # The fastpath arm's own lumilang.h comes first, because it documents a
    # different contract for lumilang_load() - a state-only change may not
    # build a screen at all - and compiling that arm against `main`'s header
    # would be describing one program with another's declarations.
    head = [Path(FASTPATH)] if (arm == "fastpath" and FASTPATH) else []
    return head + [HERE, MAIN, MAIN / "images", ROOT / "lumilang" / "include", ENGINE / "generated", ENGINE, THEME, HOST / "shim", HOST / "render", cj,
                   harness.lwjson_dir(), harness.mdi_dir()]


class Mocked(SystemExit):
    """The one thing this harness may never do."""


MOCK_REFUSAL = """
lvglcmp refuses to run against panel/test/lvmock.

The mock is a unit-test fixture: it charges a flat 256 bytes a widget, does no
layout and does no rasterisation, which is about 93% of a real render. A share
measured against it has a denominator that does not exist on the product -
measured on the same code with the same input (when lumilang.c parsed with cJSON),
cJSON's lookups were 3.3% of a render against real LVGL and 28.5% against the
mock, at the same absolute cost.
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


def build(arm, variant, outdir, cj, lib, peak=False):
    """`peak`: the suite's binaries, which count the heap and LVGL's pool together (cmp_peak.c)."""
    srcs = COMMON + ARMS[arm](cj) + ([HERE / "cmp_peak.c"] if peak else [])
    objdir = outdir / f"obj.{arm}.{variant}"
    objdir.mkdir(parents=True, exist_ok=True)
    incs = includes(cj, arm)
    refuse_the_mock(list(srcs) + incs + [harness.LVGL])
    flags = (VARIANTS[variant] + ["-std=gnu17"] + WARN + DEFINES.get(arm, []) + [f"-I{SCREENS}"] +
             ["-DLVGLCMP_WIDGETS=1"] + [f"-I{path}" for path in incs] + harness.lv_flags(harness.SCALE_REFERENCE))
    objs = []
    for s in srcs:
        o = objdir / (s.stem + ".o")
        r = subprocess.run([harness.CC] + flags + ["-c", str(s), "-o", str(o)])
        if r.returncode:
            sys.exit(f"{arm}/{variant}: {s.name} did not compile")
        objs.append(str(o))
    out = outdir / f"cmp.{arm}.{variant}"
    r = subprocess.run([harness.CC] + VARIANTS[variant] + ["-o", str(out)] +
                       objs + WRAPS + [str(lib), "-lm", "-pthread", "-ldl",
                                       f"-Wl,-rpath,{lib.parent}"])
    if r.returncode:
        sys.exit(f"{arm}/{variant}: link failed")
    refuse_the_mock([], out)
    print(f"built {out}  (real LVGL)")
    return out


def ensure_cjson():
    """Resolve cJSON, fetching the pinned tag if the lab has none.

    A fresh tinylab has host LVGL mounted and no cJSON: the copy the firmware
    compiles is a managed component, and nothing in a tinylab ever runs the
    component manager. So every agent who has pointed this suite at a new lab
    has hit the same wall and worked around it by hand - three of them so far,
    about twenty minutes each. The tarball is 2.3 MB and one second; composing
    a plugin set to obtain the same file is 160 s and half a gigabyte. This
    function is the way round it.

    Order matters: a lab that HAS the firmware's own copy uses it, so what is
    compiled here is what the panel ships, and the fetch is the last resort
    rather than the default.
    """
    for c in (ROOT / "panel" / "managed_components" / "espressif__cjson" / "cJSON",
              Path(os.environ.get("IDF_PATH", "/opt/esp/idf")) / "components" / "json" / "cJSON",
              Path(os.environ.get("CJSON_DIR", "/nonexistent"))):
        if (c / "cJSON.c").exists():
            return c, "already here"
    match = re.search(r"releases/tag/v([0-9.]+)\"",   # the host tests' pin: the firmware has no cJSON (PLG-133)
                  (ROOT / "plugin" / "plugins" / "samsung-proto" / "deps" / "cjson.json").read_text())
    tag = "v" + match.group(1) if match else "v1.7.19"
    cache = Path(os.environ.get("LVGLCMP_CACHE", "/tmp/lvglcmp-cjson"))
    d = cache / f"cJSON-{tag.lstrip('v')}"
    if not (d / "cJSON.c").exists():
        cache.mkdir(parents=True, exist_ok=True)
        tgz = cache / "cjson.tar.gz"
        urllib.request.urlretrieve(
            f"https://github.com/DaveGamble/cJSON/archive/refs/tags/{tag}.tar.gz",
            tgz)
        # filter="data" refuses members that would escape the destination and
        # strips links, devices and setuid bits. A GitHub release tarball has
        # never carried any of those, and "the archive is trusted" is exactly
        # the assumption that turns an extractall into a foothold.
        with tarfile.open(tgz) as t:
            t.extractall(cache, filter="data")
    if not (d / "cJSON.c").exists():
        sys.exit(f"fetched {tag} but {d}/cJSON.c is not there")
    os.environ["CJSON_DIR"] = str(d)
    return d, f"fetched {tag}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("outdir", type=Path)
    ap.add_argument("variant", nargs="*", help=f"any of {', '.join(VARIANTS)}; default every one")
    a = ap.parse_args()
    if set(a.variant) - set(VARIANTS):
        ap.error(f"unknown variant(s) {', '.join(sorted(set(a.variant) - set(VARIANTS)))}")
    outdir = a.outdir
    outdir.mkdir(parents=True, exist_ok=True)
    want = a.variant or list(VARIANTS)
    cj, how = ensure_cjson()
    library = harness.build_lvgl(quiet=True, depth=harness.SCALE_REFERENCE)
    print(f"cc     {harness.CC}")
    print(f"cJSON  {cj}  ({how})")
    print(f"lvgl   {library}")
    for v in want:
        for arm in ARMS:
            build(arm, v, outdir, cj, library, peak=True)
        same_fonts(outdir, v, list(ARMS))
    return 0


if __name__ == "__main__":
    sys.exit(main())
