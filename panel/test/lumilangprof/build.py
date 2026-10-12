#!/usr/bin/env python3
"""Build bench_lumilang in the variants the profiling ladder needs.

    python3 panel/test/lumilangprof/build.py <outdir> [variant ...]

Variants, and why there is more than one:

  os      -Os, the level panel/sdkconfig.qemu builds the firmware at
          (CONFIG_COMPILER_OPTIMIZATION_SIZE=y). This is the binary whose cost
          *shares* mean something, because it is the code shape the panel runs.
  attr    -O1 -fno-inline -g. lumilang.c is mostly `static`, and at -Os gcc
          inlines P(), bound(), truthy() and the grid helpers into their
          callers - which makes the cost shares honest and the *attribution*
          impossible: the calls are still made, they just no longer have a
          name. -fno-inline gives every one of them a symbol and a frame, so
          "who calls lumiv_get, and how often" has an answer.
  instr   attr + -finstrument-functions on lumilang.c, the theme and luminode.c, with
          panel/test/lumilangprof/trace.c linked in and NOT instrumented.
  pg      attr + -pg, for gprof.

The source list is panel/test/test_lumilang_algo.py's, with its test file swapped
for bench_lumilang.c: the same lumilang.c, the same fake LVGL, the same real
lumilang_theme.c, and cJSON resolved the same way (through harness.py, because
where cJSON lives differs per machine - see that file's docstring).
"""
import argparse
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent.parent
TEST = ROOT / "panel" / "test"
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CJSON and CC only

SOURCES = [
    HERE / "bench_lumilang.c",
    TEST / "lvmock" / "lv_mock.c",
    TEST / "lvmock" / "lumilang_fonts_stub.c",
    TEST / "lvmock" / "esp_stub.c",
    ROOT / "lumilang" / "engine" / "lumilang.c",
    # lumilang.c's parser from FMT-2 onwards. Instrumented with lumilang.c below,
    # because it is where the question this file was written to ask - what
    # does reading a document cost - is about to be answered. It is the
    # successor to the cJSON hypothesis, not an addition to it.
    ROOT / "lumilang" / "engine" / "luminode.c",
    ROOT / "lumilang" / "ports" / "host" / "lumilang_port_host.c",
    ROOT / "lumilang" / "engine" / "generated" / "lumilang_words.c",
    ROOT / "lumilang" / "engine" / "generated" / "lumilang_value.c",
    ROOT / "lumilang" / "engine" / "theme" / "lumilang_theme.c",
    ROOT / "lumilang" / "engine" / "theme" / "lumilang_motion.c",
    ROOT / "lumilang" / "engine" / "theme" / "lumilang_route.c",
    ROOT / "panel" / "main" / "images" / "icons_compiled.c",
]

INCLUDES = [
    TEST / "lvmock",
    ROOT / "panel" / "main",
    ROOT / "lumilang" / "include",
    ROOT / "lumilang" / "engine" / "generated",
    ROOT / "lumilang" / "engine",
    ROOT / "plugin" / "host" / "shim",
]

# What -finstrument-functions is applied to: lumilang.c is the subject, cJSON is
# the hypothesis, lumilang_theme.c is on the path. The fake LVGL is deliberately
# left out - it is not the program, it is the hole where LVGL was, and tracing
# its 256-bytes-a-widget bookkeeping would put a fake function at the top of a
# real table.
INSTRUMENTED = {"lumilang.c", "lumilang_theme.c", "cJSON.c",
                "luminode.c", "lumilang_words.c", "lumilang_value.c"}

VARIANTS = {
    "os":    (["-Os"], []),
    "attr":  (["-O1", "-fno-inline", "-g"], []),
    # -no-pie so that a function's run-time address is the address `nm`
    # prints for it. The tracer dumps raw addresses (it cannot see static
    # symbol names) and report.py resolves them from the binary; under the
    # default PIE that resolution would need the load base as well, which is
    # one more thing to get wrong for no gain in a throwaway profiling binary.
    "instr": (["-O1", "-fno-inline", "-g", "-no-pie"], ["-no-pie"]),
    "pg":    (["-O1", "-fno-inline", "-g", "-pg"], ["-pg"]),
}


def cjson():
    c = Path(harness.CJSON)
    if (c / "cJSON.c").exists():
        return c
    sys.exit(f"cJSON is not where harness.py resolves it ({c}); set $CJSON_DIR")


def build(variant, outdir, cj):
    cflags, ldflags = VARIANTS[variant]
    srcs = [str(s) for s in SOURCES] + [str(cj / "cJSON.c")]
    if variant == "instr":
        srcs.append(str(HERE / "trace.c"))
    out = outdir / f"bench_lumilang.{variant}"
    objs = []
    objdir = outdir / f"obj.{variant}"
    objdir.mkdir(parents=True, exist_ok=True)
    for s in srcs:
        name = Path(s).name
        extra = []
        if variant == "instr" and name in INSTRUMENTED:
            extra = ["-finstrument-functions"]
        o = objdir / (name + ".o")
        cmd = ([harness.CC, "-Wall", "-Wextra", "-Wno-unused-parameter"] +
               cflags + extra +
               [f"-I{p}" for p in INCLUDES] + [f"-I{cj}", f"-I{harness.lwjson_dir()}", f"-I{harness.mdi_dir()}"] +
               ["-c", s, "-o", str(o)])
        r = subprocess.run(cmd)
        if r.returncode:
            sys.exit(f"build {variant}: {name} failed")
        objs.append(str(o))
    cmd = [harness.CC] + cflags + ldflags + ["-o", str(out)] + objs + ["-lm"]
    r = subprocess.run(cmd)
    if r.returncode:
        sys.exit(f"link {variant} failed")
    print(f"built {out}")
    return out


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
    cj = cjson()
    print(f"cc     {harness.CC}")
    print(f"cJSON  {cj}")
    for v in want:
        build(v, outdir, cj)
    return 0


if __name__ == "__main__":
    sys.exit(main())
