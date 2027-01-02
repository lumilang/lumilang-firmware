#!/usr/bin/env python3
"""Compile lumilang.c + LVGL to wasm32 and render one document headlessly.

Started as a spike; `wasmsim.py check` is what makes it a check. The question
it answers is whether the panel's renderer still renders the same screens when
a pointer, a `long` and a `size_t` are four bytes instead of eight - which is
what they are on every target in plugin/targets.json and what they are not on
the machine plugin/host/harness.py runs on.

What it stands in for, and what it does not. wasm32 matches xtensa and riscv32
on the three widths above, so a struct laid out from them, a buffer sized from
`sizeof` and a ceiling derived from an allocator's pointer-sized control words
are all *the target's* arithmetic here rather than the host's. It does not
match them on stdint's spellings: `__UINT32_TYPE__` is `unsigned int` on
wasm32 exactly as it is on x86-64, and `long unsigned int` on both ESP
compilers - so the escape in 24f08f4, a generated table typed `unsigned int`
where a `uint32_t *` was wanted, compiles clean here and fails on a board.
`wasmsim.py abi` prints that table rather than leaving it to be remembered,
and `plugc size` is the tool that catches that class. A tool that stands in
for the build is as wrong as a host that stands in for the target; this one
says which parts of the target it is standing in for.

Nothing here is a second answer to a question plugin/host/harness.py already
answers. It reads that build's *knowledge* and re-points it at another
compiler:

  - the LVGL configuration is plugin/host/lv_target_config.h, passed with
    -include exactly as harness.py's lv_flags() does. That file is copied
    verbatim out of a composed set's sdkconfig by lvconf.py, so the wasm build
    goes down the same #if branches the firmware did. It is the fidelity
    guarantee and it is the reason this is worth building.
  - the sources are the ones cmd_render() names for tier 2, minus the plugin
    runtime: --doc renders a document with no plugin behind it, which is the
    path that needs neither plug.c nor a thread.
  - the driver is lumilang-engine/web/driver/host_render.c *unchanged*. Same file,
    two targets - which is what makes a pixel diff mean something.

Why wasm32 rather than another 64-bit host: pointers, long and size_t are four
bytes, the same as xtensa and riscv32. See plugin/host/README.md's first
caveat, and be456a6.

`check`, `diff` and poolsweep.py draw the module through wasmrun.mjs (node's engine); `render` and `ram` run it
under WAMR's interpreter (wasmrun.c).
"""
import argparse
import concurrent.futures
import os
import re
import json
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
HOST = ROOT / "plugin" / "host"
PANEL_MAIN = ROOT / "panel" / "main"
LVGLCMP = ROOT / "panel" / "test" / "lvglcmp"

LVGL = ROOT / "panel" / "managed_components" / "lvgl__lvgl"
if not LVGL.exists() and os.environ.get("LVGL_DIR"):
    LVGL = Path(os.environ["LVGL_DIR"])

# Imported, not copied. Which files are "the theme" is declared once, in
# panel/main/CMakeLists.txt, and harness.py already reads it there -
# theme_sources() exists precisely so tier 2 does not carry a second list. A
# list pasted here would be wrong the first time a face is added, and the way
# it would fail is a render of a theme no panel has. Nothing in harness.py
# runs on import; main() is guarded.
sys.path[:0] = [str(HOST), str(ROOT / "lumilang"), str(ROOT / "tools")]             # lumilang/: libdoc (FMT-5)
from labcpu import cpu_quota  # noqa: E402
import harness                                              # noqa: E402
import libdoc                                               # noqa: E402
import panelformat                                          # noqa: E402

# harness.py's lookup, so both tiers find cJSON in the same order (#740).
CJSON = harness.CJSON
WASI = Path(os.environ.get("WASI_SDK", "/opt/wasi-sdk/sdk"))
# harness.WAMR is cap_wasm's build, which cannot load a wasi-libc module; a
# tinylab mounts the reference-types twin that can beside it, in ref/.
WAMR = harness.WAMR
if (WAMR / "ref" / "lib").is_dir():
    WAMR = WAMR / "ref"

BUILD = HERE / "build"
CC = str(WASI / "bin" / "clang")
AR = str(WASI / "bin" / "llvm-ar")
JOBS = int(os.environ.get("HOST_JOBS", cpu_quota()))   # the CPUs this container is granted, not the node's
# Every compile, archive and link takes one: variants built at once (mkwebsim.py) stay within HOST_JOBS processes.
SLOTS = threading.BoundedSemaphore(JOBS)
ARCHIVE_LOCKS = {}
OPT = os.environ.get("WASM_OPT", "-Os")

WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter"]


class Refused(Exception):
    pass


def compile_cache():
    """(prefix, environment) of a wasi-sdk compile: through ccache in its own directory where CI set one
    (tools/ci_host_ccache.sh --wasm), so the host compiles' CCACHE_DIR and compiler check stay theirs; else ([], None)."""
    directory, ccache = os.environ.get("WASMSIM_CCACHE_DIR"), shutil.which("ccache")
    if not directory or not ccache:
        return [], None
    return [ccache], {**os.environ, "CCACHE_DIR": directory, "CCACHE_MAXSIZE": os.environ.get("WASMSIM_CCACHE_MAXSIZE", "1G"),
                      "CCACHE_COMPILERCHECK": os.environ.get("WASMSIM_CCACHE_COMPILERCHECK", "content")}


CACHE_PREFIX, CACHE_ENVIRONMENT = compile_cache()


def run_in_slot(command, environment=None):
    with SLOTS:
        return subprocess.run(command, capture_output=True, text=True, env=environment)


def rel(p):
    try:
        return str(Path(p).relative_to(ROOT))
    except ValueError:
        return str(p)


def lv_flags(depth=None):
    """harness.py's lv_flags() for the depth override, with only the objects and unread-arms guards and no trap:
    harness.ref_lv_config() derives the patched header, so this file does not carry a second copy of that patch.
    """
    conf = HOST / "lv_target_config.h" if not depth else harness.ref_lv_config(depth)
    return [f"-I{LVGL}", f"-I{LVGL / 'src'}", f"-I{LVGL.parent}", f"-include{conf}", *harness.LV_ASSERT_FLAGS,
            *harness.PIXEL_METER_FLAGS, "-DLUMILANG_LV_NO_OBJECTS=1", "-DLUMILANG_LV_NO_UNREAD=1"]


# The wasm feature set a WAMR interpreter can read. clang 23 defaults to
# reference-types and call-indirect-overlong, which encodes call_indirect's
# table index as `80 80 80 80 00`; WAMR built with WASM_BUILD_REF_TYPES=0
# rejects it and names only the first feature. These flags are necessary and
# NOT sufficient: wasi-sdk's prebuilt libc.a carries the overlong encoding in
# its own code, which no flag on our sources undoes - tools/wasmsim/wamr-reftypes.sh
# is the other half. None of this constrains wasm32 or a browser.
WASM_FEATURES = ["-mno-reference-types", "-mno-call-indirect-overlong"]


# metercal.py compiles natively with these too: no wasm-only flag here.
SOURCE_FLAGS = ["-D__WASMSIM__=1", "-ffunction-sections", "-fdata-sections"]


def build_roots():
    """{directory a module build reads: the name a __FILE__ in the module gives it}."""
    return {ROOT: ".", LVGL: "lvgl", CJSON: "cjson", WASI: "wasi-sdk", harness.fetchdep.cache_root(): "fetchdep"}


def path_flags():
    """No build directory in the module: a __FILE__ of another length moves the statics after it, and with them the instruction counts."""
    outer_first = sorted(build_roots().items(), key=lambda item: len(str(item[0])))   # a nested directory's map must win
    return [f"-ffile-prefix-map={directory}={name}" for directory, name in outer_first]


def refuse_build_directories(module):
    held = module.read_bytes()
    found = sorted(str(directory) for directory in build_roots() if f"{directory}/".encode() in held)
    if found:
        module.unlink()
        raise Refused(f"{rel(module)} holds the build directory {', '.join(found)}: its counts would change with the path (path_flags)")


def target_flags():
    return ["--target=wasm32-wasip1"] + SOURCE_FLAGS + WASM_FEATURES + path_flags()


def compile_all(units, flags, outdir, label):
    objs, todo, seal = harness.kept_objects(CC, units, flags, outdir)
    errors = []

    def one(job):
        src, obj, dep, extra = job
        command = CACHE_PREFIX + [CC, "-c", str(src), "-o", str(obj), "-MMD", "-MF", str(dep)] + flags + extra
        r = run_in_slot(command, CACHE_ENVIRONMENT)   # namecheck: ok the name of the unchanged lines below
        if r.returncode != 0:
            errors.append((src, r.stderr.strip()))
        elif r.stderr.strip():
            print(r.stderr.strip(), file=sys.stderr)

    with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as pool:
        list(pool.map(one, todo))
    if errors:
        src, msg = errors[0]
        raise Refused(f"{label}: {rel(src)} did not compile for wasm32\n{msg}"
                      + (f"\n  ({len(errors) - 1} more failed)" if len(errors) > 1 else ""))
    seal()
    return objs, len(todo)


def build_lvgl(depth=None):
    """Every .c under src/, which is what the ESP-IDF component does - and
    what harness.py's build_lvgl() does, patches included, for the same
    reason: the set of sources must not be a place the host and the target
    differ.

    `depth`, when given, builds the full-colour-depth reference archive
    instead (harness.ref_lv_config()) into its own path - a real target is
    never anything but 16, so this is only ever the docs site's comparison
    module (tools/websim/mkwebsim.py's render_ref32.wasm)."""
    conf = HOST / "lv_target_config.h"
    if not conf.exists():
        raise Refused("plugin/host/lv_target_config.h is missing.\n"
                      "  python3 plugin/host/lvconf.py generate")
    if not (LVGL / "src").is_dir():
        raise Refused(f"no LVGL sources under {LVGL}")
    suffix = harness.depth_suffix(depth)
    units = harness.lvgl_units(LVGL)
    flags = [OPT, "-std=gnu17", "-w"] + target_flags() + lv_flags(depth)
    t0 = time.time()
    lib = BUILD / f"liblvgl_wasm{suffix}.a"
    # Variants of one depth share this archive (py, debug and the twin): one builds it, the others wait and link it.
    with ARCHIVE_LOCKS.setdefault(suffix, threading.Lock()):
        objs, built = compile_all(units, flags, BUILD / f"lvgl{suffix}", "lvgl")
        if harness.lvgl_relink(lib, units, built):
            lib.unlink(missing_ok=True)
            archived = run_in_slot([AR, "rcs", str(lib)] + [str(object_file) for object_file in objs])
            if archived.returncode != 0:
                raise Refused("could not archive wasm LVGL:\n" + archived.stderr.strip())
            harness.record_lvgl_link(lib, units)
    print(f"lvgl: {len(objs)} objects, {built} compiled, {time.time() - t0:.1f}s "
          f"-> {rel(lib)}")
    return lib, objs


def app_sources(more=()):
    """What tier 2 compiles for a --doc render, minus the plugin runtime.

    host_render.c is taken unchanged. Its plugin branch (hp_boot/hp_open/...)
    is unreachable when --doc is given but still has to link, so
    wasm_noplug.c supplies those symbols and nothing else - see its header.
    """
    return ([harness.ENGINE / n for n in ("lumilang.c", "lumilang_dump.c", "luminode.c", "luminode_merge.c",
                                          "generated/lumilang_words.c", "generated/lumilang_value.c")]
            + [harness.PORT_HOST_SRC, harness.lwjson_source()]
            + harness.view_sources()
            + [harness.ENGINE / "lumibundle.c"]   # builtin_doc.c's; its port ops are wasm_noplug.c's
            + harness.theme_sources() + list(more)
            + [harness.WEB / "driver" / "host_render.c",
               HOST / "render" / "png_write.c",
               HOST / "core" / "host_shim.c",
               harness.cjson_c(),
               HERE / "wasm_noplug.c",
               LVGLCMP / "cmp_heap.c"])


def app_includes():
    return [HOST / "shim", HOST / "core", HOST / "fakes", HOST / "render",
            ROOT / "panel" / "components" / "plug" / "include", ROOT / "components" / "board_io" / "include", CJSON,
            PANEL_MAIN, *harness.ENGINE_INCS, harness.lwjson_dir(), harness.mdi_dir(), harness.screens_dir(), LVGLCMP, HERE]


# Every allocation the module makes goes through lvglcmp's cmp_heap.c, so the
# heap figure a render reports is counted as lvglcmp counts it. @req CAP-6
HEAP_WRAP = ["-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,"
             "--wrap=strdup"]


# @req WEB-23 - what a context of the module owns: every writable static of the app's objects, swapped by the
# host with lumilang_ctx_select(). Theme, cJSON, PNG and heap accounting are one per instance, and so are
# host_render.c's g_* and the two below (the call's line, the heap mark).
CTX_SHARED_OBJS = {"cJSON", "png_write", "cmp_heap"}
CTX_SHARED_SYMS = {"s_res_line", "s_heap_at_mark", "s_software_dispatch"}   # the last: LVGL's one software unit calls the frame list in every context
MAP_STATIC = re.compile(r"^\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)\s+\S*/app[^/]*/(\w+)\.o:\(\.(?:data|bss)\.(\S+)\)$")


def ctx_table(mapfile, shared_objs):
    """render.ctx.json's blocks: [address, bytes] of each run of per-context statics, from the link map."""
    runs = []
    for line in mapfile.read_text().splitlines():
        m = MAP_STATIC.match(line)
        if not m or m[3] in shared_objs:
            continue
        name = m[4].rsplit(".", 1)[-1]
        if name in CTX_SHARED_SYMS or name.startswith("g_"):
            continue
        runs.append((int(m[1], 16), int(m[2], 16)))
    blocks = []
    for a, n in sorted(runs):
        if blocks and a == blocks[-1][0] + blocks[-1][1]:
            blocks[-1][1] += n
        else:
            blocks.append([a, n])
    if not blocks:
        raise Refused(f"no per-context statics in {rel(mapfile)}: has the map's format changed?")
    return {"blocks": blocks}


def write_ctx_table(suffix, mapfile):
    if not mapfile:   # a table from another link would swap the wrong bytes
        (BUILD / f"render{suffix}.ctx.json").unlink(missing_ok=True)
        return
    shared = CTX_SHARED_OBJS | {t.stem for t in harness.theme_sources()}
    (BUILD / f"render{suffix}.ctx.json").write_text(
        json.dumps(ctx_table(BUILD / f"render{suffix}.map", shared)) + "\n")


# @req PLG-103 - the python capability in the module: MicroPython raises with setjmp/longjmp, which wasm32 does
# only through the exception-handling proposal (with reference types); a browser has both, the WAMR runner
# the checks use has neither, so this module is built without WASM_FEATURES and never run there.
PYTHON_SETJMP_FLAGS = ["-mllvm", "-wasm-enable-sjlj"]


def python_parts(python):
    """(sources, includes, link flags, per-source flags, compile flags, wasm features) the python capability
    adds; without it, WASM_FEATURES alone. Its module drops them: exception handling needs reference types."""
    if not python:
        return [], [], [], {}, [], WASM_FEATURES
    sources, includes, link, per_source = harness.python_real_parts()
    return sources, includes, PYTHON_SETJMP_FLAGS + ["-lsetjmp"] + link, per_source, \
        ["-DPANEL_PYTHON=1", "-DLUMILANG_TRANSPARENT_GROUND=1"] + PYTHON_SETJMP_FLAGS, []   # a page shows through a card (HA-322)


def module_suffix(depth, tag, debug, python, frame_list=False):
    """render{suffix}.wasm: the depth, the density, a debug, a frame-list or a python build."""
    return harness.depth_suffix(depth) + tag + ("-debug" if debug else "") + ("-list" if frame_list else "") + ("-py" if python else "")


# The frame list's module: 32-bit colour, every draw into the list a WebGL2 page draws (lumilang/frame_list/webgl/). @req CAP-15
def frame_list_parts(density):
    """(LVGL depth, sources, compile flags) of a frame-list build at either density."""
    frame_list = ROOT / "lumilang" / "frame_list" / "webgl" / "frame_list_wasm.c"
    return "android-2x" if density else "android", [harness.ENGINE / "lumilang_frame_list.c", harness.ENGINE / "lumilang_frame_mesh.c", frame_list], \
        ["-DLUMILANG_FRAME_LIST=1", "-DLUMILANG_FULL_COLOUR=1"]


def build_module(mapfile=True, depth=None, debug=False, density=False, python=False, frame_list=False):
    """`depth`: the full-colour-depth reference module - render_{depth}.wasm,
    built from the identical app_sources() (host_render.c's own
    LV_COLOR_DEPTH==32 flush_cb branch handles the pixel format), never the
    module any real board's fidelity claim (WEB-7) rests on. `density`:
    render-2x.wasm, --density 2's own module (lumilang.h's LUMILANG_DENSITY);
    render.wasm and the meter's twin are built without it. `frame_list`: render-list.wasm or render-2x-list.wasm, which a page draws with WebGL2."""
    if density and depth:
        raise Refused("a --density 2 module is built at the real colour depth only")
    lv_depth, tag, more_srcs, more_flags, _ = harness.density_parts(density)
    if frame_list:
        lv_depth, list_sources, list_flags = frame_list_parts(density)
        more_srcs, more_flags = more_srcs + list_sources, more_flags + list_flags
    lib, _ = build_lvgl(lv_depth or depth)
    # `debug`: render-debug.wasm, with tools/lumilangdump (UI-65) and $PANEL_DEBUG_MODULES; never published.
    srcs = list(dict.fromkeys(app_sources(more_srcs) + ([harness.LUMILANGDUMP_SRC, *harness.debug_modules()] if debug else [])))
    added_sources, added_includes, added_link, per_source, added_flags, features = python_parts(python)
    srcs += added_sources
    incs = [p for p in app_includes() + added_includes if p.exists()]
    flags = ([OPT, "-std=gnu17"] + WARN + ["--target=wasm32-wasip1"] + SOURCE_FLAGS + features + path_flags()
             + [f"-I{p}" for p in incs] + lv_flags(lv_depth or depth)
             + more_flags + (["-DLUMILANG_DEBUG_HOOKS=1"] if debug else []) + added_flags)
    suffix = module_suffix(depth, tag, debug, python, frame_list)
    units = [(s, s.stem, per_source.get(s, [])) for s in srcs]
    t0 = time.time()
    objs, built = compile_all(units, flags, BUILD / f"app{suffix}", "app")
    out = BUILD / f"render{suffix}.wasm"
    # host_render.c's lumilang_frame() exports itself; __wasm_call_ctors does
    # not, and a host that calls lumilang_frame() instead of _start has to run
    # it or the module's constructors never run. Exporting it costs nothing
    # and changes nothing for a host that does call _start.
    link = [CC, "--target=wasm32-wasip1", OPT, "-o", str(out)] + features \
        + [str(o) for o in objs] + [str(lib), "-lm", "-Wl,--gc-sections",
                                    "-Wl,--export=__wasm_call_ctors"] + HEAP_WRAP + added_link
    if mapfile:
        link += [f"-Wl,-Map={BUILD / f'render{suffix}.map'}"]
    linked = run_in_slot(link)
    if linked.returncode != 0:
        raise Refused("wasm link failed\n" + linked.stderr.strip())
    refuse_build_directories(out)
    write_ctx_table(suffix, mapfile)
    print(f"app:  {len(objs)} objects, {built} compiled, {time.time() - t0:.1f}s "
          f"-> {rel(out)}  {out.stat().st_size:,} B")
    return out


# --------------------------------------------------------------------------
# the runners: node's engine, and WAMR plus the WASI shim it does not have
# --------------------------------------------------------------------------

# Takes wasmrun's command line, so a caller runs either one the same way.
NODE_RUNNER = HERE / "wasmrun.mjs"


def build_runner():
    lib = WAMR / "lib" / "libvmlib.a"
    inc = WAMR / "include"
    if not lib.exists() or not (inc / "wasm_export.h").exists():
        raise Refused(
            f"needs WAMR built for this machine at {WAMR}. In a lab it arrives\n"
            f"  as a read-only mount from the seed-wamr initContainer in\n"
            f"  the lab's template.")
    out = BUILD / "wasmrun"
    BUILD.mkdir(parents=True, exist_ok=True)
    src = HERE / "wasmrun.c"
    cmd = [os.environ.get("HOSTCC", "cc"), "-O2", "-std=gnu17", "-o", str(out),
           str(src), f"-I{inc}", str(lib), "-lpthread", "-lm"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise Refused("runner did not build\n" + r.stderr.strip())
    print(f"wamr: {rel(out)} (WAMR {(WAMR / 'VERSION').read_text().strip()} "
          f"classic interpreter)")
    return out



# --------------------------------------------------------------------------
# size, which is the number the browser question turns on
# --------------------------------------------------------------------------

# wasm-ld's map is:  Addr  Off  Size  Out  In  Symbol, with the input-object
# line carrying "<path>:(<symbol>)" and its symbols indented under it. Summing
# the object lines attributes every byte of CODE and DATA to the file that
# brought it, which is what "LVGL core, lumilang.c, fonts" asks for. The symbol
# lines are skipped rather than summed: they repeat their object's size.
MAP_IN = re.compile(r"^\s*\S+\s+([0-9a-f]+)\s+([0-9a-f]+)\s+(\S.*?):\((.*)\)\s*$")


def group_of(path):
    p = path.replace("\\", "/")
    if "/build/lvgl/" in p or "liblvgl_wasm.a" in p:
        return "LVGL core"
    name = p.rsplit("/", 1)[-1]
    if name.startswith("hearth_") or name.startswith("icons_"):
        return "fonts (hearth + icons)"
    if name.startswith("lumilang_theme"):
        return "theme (token model)"
    if name == "lumilang.o":
        return "lumilang.c"
    if name in ("lumilang_dump.o", "navbar.o", "lumilangdump.o"):
        return "lumilang_dump.c, navbar.c"
    if name == "cJSON.o":
        return "cJSON"
    if name in ("host_render.o", "png_write.o", "host_shim.o", "wasm_noplug.o"):
        return "tier-2 driver (host_render, png_write, shim)"
    if "wasi-sysroot" in p:
        return "wasi-libc"
    return "linker internals"


def cmd_size(a):
    wasm = BUILD / "render.wasm"
    mp = BUILD / "render.map"
    if not wasm.exists() or not mp.exists():
        raise Refused("build it first: tools/wasmsim/wasmsim.py build")

    groups, seen = {}, set()
    for line in mp.read_text().splitlines():
        m = MAP_IN.match(line)
        if not m:
            continue
        off, size, path, sym = m.groups()
        key = (path, sym, off)
        if key in seen:
            continue
        seen.add(key)
        g = group_of(path)
        groups[g] = groups.get(g, 0) + int(size, 16)

    total = wasm.stat().st_size
    stripped = BUILD / "render.stripped.wasm"
    subprocess.run([str(WASI / "bin" / "llvm-strip"), "-o", str(stripped), str(wasm)],
                   check=True, capture_output=True)
    import gzip
    gz = len(gzip.compress(stripped.read_bytes(), 9))

    attributed = sum(groups.values())
    print(f"{'':44}{'bytes':>10}  {'%':>6}")
    print("-" * 62)
    for g, n in sorted(groups.items(), key=lambda kv: -kv[1]):
        print(f"{g:44}{n:>10,}  {100.0 * n / attributed:>5.1f}%")
    print("-" * 62)
    print(f"{'attributed code+data':44}{attributed:>10,}")
    print(f"{'debug sections, name, producers':44}{total - attributed:>10,}"
          "   (stripped out below)")
    print(f"{'':44}{'':>10}")
    print(f"{'render.wasm as linked (' + OPT + ')':44}{total:>10,}")
    print(f"{'llvm-strip':44}{stripped.stat().st_size:>10,}")
    print(f"{'gzip -9 of the stripped module':44}{gz:>10,}   "
          "<- what a browser would fetch")
    return 0


# --------------------------------------------------------------------------
# driver
# --------------------------------------------------------------------------

def cmd_build(a):
    build_module(depth=a.depth, debug=a.debug, density=a.density == 2, frame_list=a.frame_list)
    build_runner()
    return 0


def cmd_render(a):
    wasm = build_module(depth=a.depth, density=a.density == 2)
    run = build_runner()
    argv = [str(run), "--dir", str(ROOT), "--dir", str(BUILD), "--", str(wasm),
            "--size", a.size, "--dpi", str(a.dpi), "--shape", a.shape,
            "--nav", a.nav, "--scale", str(a.scale), "--tick", str(a.tick),
            "--seed", str(a.seed), "--doc", str(Path(a.doc).resolve())]
    if a.png:
        argv += ["--png", a.png]
    if a.state:
        argv += ["--state", a.state]
    if a.no_tree:
        argv += ["--no-tree"]
    if a.density == 2:
        argv += ["--density", "2"]
    t0 = time.time()
    r = subprocess.run(argv)
    print(f"wasm: run {(time.time() - t0) * 1000:.0f}ms under WAMR")
    return r.returncode



# --------------------------------------------------------------------------
# the ABI, asked of each compiler rather than remembered
# --------------------------------------------------------------------------

# -dM -E over an empty file: no sysroot, no link, no run, a few milliseconds,
# and it works for a cross compiler that cannot execute anything on this
# machine. Which is the point - the three ESP compilers can be asked the same
# question as the two that can run here, so "wasm32 is the target's word size"
# stops being a claim in a README and becomes a row in a table.
ABI_MACROS = ("__SIZEOF_POINTER__", "__SIZEOF_LONG__", "__SIZEOF_SIZE_T__",
              "__UINT32_TYPE__", "__INTPTR_TYPE__")


def abi_of(argv):
    r = subprocess.run(list(argv) + ["-dM", "-E", "-x", "c", "-"],
                       input="", capture_output=True, text=True)
    if r.returncode != 0:
        return None
    out = {}
    for line in r.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3 and parts[1] in ABI_MACROS:
            out[parts[1]] = parts[2].strip()
    return out or None


def compilers():
    """(label, argv) for every compiler on this machine worth asking.

    The ESP ones are looked for and skipped when absent rather than required:
    a GitHub runner has no IDF, and the two rows that matter there - the host
    and wasm32 - are the two that are always present. When they *are* here,
    the table is the whole argument for this tool in one screen.
    """
    found = [("host (cc)", [os.environ.get("HOSTCC", "cc")]),
             ("wasm32-wasip1", [CC, "--target=wasm32-wasip1"])]
    esp = Path(os.environ.get("IDF_TOOLS_PATH", "/opt/esp")) / "tools"
    for pat, label in (
            ("xtensa-esp-elf/*/*/bin/xtensa-esp32s3-elf-gcc", "esp32s3 (xtensa)"),
            ("xtensa-esp-elf/*/*/bin/xtensa-esp32-elf-gcc", "esp32 (xtensa)"),
            ("riscv32-esp-elf/*/*/bin/riscv32-esp-elf-gcc", "esp32c3 (riscv32)")):
        m = sorted(esp.glob(pat))
        if m:
            found.append((label, [str(m[-1])]))
    return found


WORD_SIZE_COLUMNS = (("__SIZEOF_POINTER__", "ptr"), ("__SIZEOF_LONG__", "long"),
                     ("__SIZEOF_SIZE_T__", "size_t"), ("__UINT32_TYPE__", "uint32_t"))


def _print_word_size_table(rows):
    print(f"{'':20}" + "".join(f"{heading:>18}" for _, heading in WORD_SIZE_COLUMNS))
    print("-" * (20 + 18 * len(WORD_SIZE_COLUMNS)))
    for label, macros in rows:
        print(f"{label:20}" + "".join(f"{macros.get(macro, '?'):>18}" for macro, _ in WORD_SIZE_COLUMNS))


def _macro_words(macros):
    return ", ".join(macro.strip("_").lower() for macro in macros)


def _print_target_comparison(wasm, targets):
    columns = [macro for macro, _ in WORD_SIZE_COLUMNS]
    same = [macro for macro in columns if macro != "__UINT32_TYPE__"
            and all(target.get(macro) == wasm.get(macro) for target in targets.values())]
    different = [macro for macro in columns
                 if any(target.get(macro) != wasm.get(macro) for target in targets.values())]
    print()
    print("wasm32 is the target's word size for: " + _macro_words(same))
    if different:
        print("wasm32 is NOT the target on:          " + _macro_words(different)
              + "  <- plugc size is the tool for these (#55, 24f08f4)")


def _print_host_only_note(host):
    print()
    print("no ESP compiler here, so this table is host against wasm32 only.")
    if host:
        print("Every target in plugin/targets.json is 4/4/4 and spells "
              "uint32_t 'long unsigned int';")
        print("wasm32 matches the first three and not the fourth. "
              "See this file's header.")


def cmd_abi(a):
    rows = [(label, abi_of(argv)) for label, argv in compilers()]
    rows = [(label, abi) for label, abi in rows if abi]
    if not rows:
        raise Refused("no compiler here could be asked for its macros")
    _print_word_size_table(rows)
    by_label = dict(rows)
    wasm = by_label.get("wasm32-wasip1")
    targets = {label: macros for label, macros in by_label.items() if label not in ("host (cc)", "wasm32-wasip1")}
    if wasm and targets:
        _print_target_comparison(wasm, targets)
    elif wasm:
        _print_host_only_note(by_label.get("host (cc)"))
    return 0


# --------------------------------------------------------------------------
# every document, at every geometry the project designs for
# --------------------------------------------------------------------------

# lumilang/TOUCH.md section 13's table, which is the list of panels a document is
# expected to work on. Written here rather than parsed out of the prose,
# because a markdown table is not an interface - but it is one list, and if
# that one moves this is where it is wrong.
SHIPPED = (("320x240", "rect"), ("480x320", "rect"), ("800x480", "rect"),
           ("480x480", "rect"), ("240x240", "round"), ("466x466", "round"))


def documents(examples=None):
    # The fixtures are here on purpose. They are the documents written to
    # exercise the layout engine rather than to look like screens - every
    # `align`, every `justify`, `wrap`, `%`, millimetres at four densities, a
    # grid and its spans - which makes them exactly the documents a word-size
    # difference would move. The shipped screens below use a fraction of that
    # surface between them.
    docs = sorted(list((ROOT / "lumilang").glob("*.lumi.json"))
                  + list((ROOT / "lumilang" / "fixtures").glob("*.lumi.json"))
                  + [p for p in (ROOT / "lumilang" / "examples").glob("*/*.lumi.json")
                     if examples is None or p.parent.name in examples]
                  + list((ROOT / "plugin" / "plugins").glob("*/*.lumi.json")))
    # diff_doc writes into BUILD / "diff" / doc.stem, and cmd_check renders
    # documents in parallel (one thread per doc): two documents sharing a
    # stem would be two threads writing the same directory at once, and the
    # only symptom is a flaky comparison neither thread caused.
    stems = [d.stem for d in docs]
    dupes = {s for s in stems if stems.count(s) > 1}
    if dupes:
        raise Refused("document stems collide, unsafe for parallel diff_doc "
                      "output dirs: " + ", ".join(sorted(dupes)))
    return docs


# Two documents can fail at once in cmd_check()'s parallel loop; unlocked, their diffs interleave.
_PRINT_LOCK = threading.Lock()

# A CAP-1 pool figure moves with word size (LUMILANG_BYTES's two columns, TLSF); its verdict and counts must not.
_POOL_FIGURE = re.compile(r"\d+(?=%| B\b| needed| free| now free| more widgets)")


def _norm_log(s):
    """A render's output less what cannot match across word size."""
    # @@MEM: TLSF's control structures are pointer-sized, so LVGL's pool
    # differs by design (63,080 usable bytes on x86-64, 64,156 on wasm32).
    # @@PNG: the output path is an argument, and the pixels are compared.
    # @@LUMILANG heap_*: only the wasm build counts; `ram` checks those.
    drop = ("tier 2", "@@MEM ", "@@PNG ")
    lines = [re.sub(r',"heap_peak":\d+,"heap_live":\d+', "", line)
             for line in s.splitlines() if not line.startswith(drop)]
    return [_POOL_FIGURE.sub("#", line) if "(lumilang)" in line and "pool" in line else line for line in lines]


# A page one build refuses and the other builds, by word size and not a bug (#3235): LUMILANG_BYTES charges each build its own
# column against a pool scaled to match (CAP-1). wasm32's build is the board's verdict. Both verdicts are held, and an
# entry whose builds agree fails until removed. document: (the build that refuses, "host" or "wasm32"; its page).
WORD_SIZE_VERDICTS = {}


def _word_size_verdict(host, wasm, refusing_build, page):
    """None when `refusing_build` refused `page` (F111, exit 3) and the other built the document, else what happened."""
    refused, built = (host, wasm) if refusing_build == "host" else (wasm, host)
    other = "wasm32" if refusing_build == "host" else "host"
    marker = f"refusing the build: page '{page}'"
    if refused.returncode == 3 and marker in refused.stderr and built.returncode == 0 and "refusing" not in built.stderr:
        return None
    return (f"{refusing_build} was to refuse page '{page}' and {other} to build it (WORD_SIZE_VERDICTS); {refusing_build} "
            f"{'refused it' if marker in refused.stderr else 'did not'} (exit {refused.returncode}), {other} exited "
            f"{built.returncode}{' refusing' if 'refusing' in built.stderr else ''}. If the two now agree, remove the entry")


def _recorded_verdict(host, wasm, verdict, where, verbose):
    """_diff_one_geometry()'s answer for a document WORD_SIZE_VERDICTS records: whether its verdict held."""
    instead = _word_size_verdict(host, wasm, *verdict)
    if verbose:
        print(f"{where} verdict={'as recorded' if instead is None else 'DIFFER'}")
    if instead is not None:
        with _PRINT_LOCK:
            print("  " + instead)
    return instead is None


def _doc_summary(doc, res):
    """cmd_check()'s line for one document, and how many of its renders held a verdict WORD_SIZE_VERDICTS records."""
    good, verdict = sum(1 for _, _, ok in res if ok), WORD_SIZE_VERDICTS.get(rel(doc))
    what = (f"verdicts as recorded ({verdict[0]} refuses page '{verdict[1]}', the other builds)" if verdict
            else "geometries identical")
    return f"{'ok ' if good == len(res) else 'DIFFER'} {rel(doc):58} {good}/{len(res)} {what}", good if verdict else 0


def _no_png(*pngs):
    """`pngs`, deleted: a refused render writes none, and a stale one would pass for it."""
    for png in pngs:
        png.unlink(missing_ok=True)
    return pngs


def _same_png(hp, wp):
    """Both pictures byte-identical, or neither drawn: a document both builds refuse (CAP-1) draws none."""
    if not hp.exists() and not wp.exists():
        return True
    return hp.exists() and wp.exists() and hp.read_bytes() == wp.read_bytes()


def _render_both(run, wasm, doc, geo, shape, plugin, scale, tick, seed, out):
    """The host's and wasm32's render of one (doc, geometry), and where each writes its PNG."""
    common = ["--size", geo, "--shape", shape, "--scale", str(scale),
              "--tick", str(tick), "--seed", str(seed)]
    hp, wp = _no_png(out / f"host-{geo}.png", out / f"wasm-{geo}.png")
    h = _harness_render(plugin, "--doc", str(doc), "--png", str(out / "host"), *common)
    w = subprocess.run(
        [str(run), "--", str(wasm), "--doc", str(doc),
         "--png", str(out / "wasm")] + common,
        capture_output=True, text=True)
    return h, w, hp, wp


def _diff_one_geometry(run, wasm, doc, geo, shape, plugin, scale, tick, seed,
                       verbose, out):
    """One (doc, geometry) unit of diff_doc(). Returns ok."""
    h, w, hp, wp = _render_both(run, wasm, doc, geo, shape, plugin, scale, tick, seed, out)
    dump = _norm_log(h.stdout.replace(str(out / "host"), "")) == \
        _norm_log(w.stdout.replace(str(out / "wasm"), ""))
    err = (h.returncode, _norm_log(h.stderr)) == (w.returncode, _norm_log(w.stderr))
    pix = _same_png(hp, wp)
    ok = dump and err and pix
    if verbose:
        print(f"{geo:9} {shape:6} pixels={'same' if pix else 'DIFFER'} "
              f"tree={'same' if dump else 'DIFFER'} "
              f"log={'same' if err else 'DIFFER'}")
    if not ok:
        import difflib
        with _PRINT_LOCK:
            if not err:
                for line in difflib.unified_diff(_norm_log(h.stderr), _norm_log(w.stderr),
                                                 "host", "wasm", lineterm=""):
                    print("  " + line)
            if not dump:
                for line in difflib.unified_diff(_norm_log(h.stdout), _norm_log(w.stdout),
                                                 "host", "wasm", lineterm=""):
                    print("  " + line)
            if not pix and dump and err:
                print(f"  the trees agree and the pixels do not: {rel(hp)} "
                      f"against {rel(wp)}")
    return ok


def sent_path(doc, into):
    """`doc` as a sender writes it to a panel: its `use` inlined (libdoc) and its paint on nodes moved into `style`, which is
    where the renderer reads it (panelformat). harness.py does the second itself; the wasm module draws the file it is given."""
    return panelformat.emitted(libdoc.resolved_path(doc, into))


def diff_doc(run, wasm, doc, geometries, plugin="clock-faces",
             scale=1.0, tick=1000, seed=1, verbose=True):
    """Render one document both ways at each geometry. Returns [(geo, ok)].

    harness.py is invoked rather than imported for the native render: it owns
    that build and this must not become a second way to produce one.
    """
    out = BUILD / "diff" / doc.stem
    out.mkdir(parents=True, exist_ok=True)
    results, verdict = [], WORD_SIZE_VERDICTS.get(rel(doc))
    resolved = sent_path(doc, out)
    for geo, shape in geometries:
        if verdict:
            h, w, _, _ = _render_both(run, wasm, resolved, geo, shape, plugin, scale, tick, seed, out)
            ok = _recorded_verdict(h, w, verdict, f"{geo:9} {shape:6}", verbose)
        else:
            ok = _diff_one_geometry(run, wasm, resolved, geo, shape, plugin, scale,
                                    tick, seed, verbose, out)
        results.append((geo, shape, ok))
    return results


def _render_all_docs(run, wasm, docs, geometries, plugin):
    """cmd_check()'s per-document diff_doc() calls, threaded.

    Each doc's diff_doc() is independent of every other's; documents()'s
    stem-uniqueness guard is what makes their separate BUILD/"diff"/<stem>
    dirs safe to write concurrently. Same ThreadPoolExecutor pattern as
    compile_all() above, for the same reason: subprocess-bound work, so GIL
    contention is not a concern. Order is preserved (pool.map's contract).
    """
    def one(doc):
        return diff_doc(run, wasm, doc, geometries, plugin=plugin,
                        verbose=False)

    # test_websim.js compares against every PNG under diff/ and CI parks BUILD between
    # jobs (CI-12): a document not rendered now must leave no reference from another commit.
    shutil.rmtree(BUILD / "diff", ignore_errors=True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as pool:
        return list(pool.map(one, docs))


def _harness_render(plugin, *args):
    return subprocess.run([sys.executable, str(HOST / "harness.py"), "render", plugin, *args],
                          capture_output=True, text=True)


def build_both(plugin):
    """The wasm module, its runner and harness.py's tier-2 build, before any
    render is compared: a render that builds prints the compiler's warnings on
    its stderr, which the log comparison read as a difference (#1102, #1120)."""
    wasm = build_module()
    build_runner()   # not what draws here: the scheduled patbench.py step expects a check to leave wasmrun built
    r = _harness_render(plugin, "--no-tree")
    if r.returncode != 0:
        raise Refused(f"harness.py render {plugin} failed before any "
                      f"comparison:\n{(r.stderr or r.stdout).strip()[-2000:]}")
    return wasm, NODE_RUNNER


def _smoke_load(run, wasm):
    """Load the module once first: a runtime that cannot read it fails every render, and forty rows of DIFFER read like forty findings."""
    smoke = subprocess.run([str(run), "--", str(wasm), "--doc",
                            str(documents()[0]), "--no-tree"],
                           capture_output=True, text=True)
    if smoke.returncode == 127 or "wasmrun.mjs: load:" in smoke.stderr:
        raise Refused("node cannot load the module:\n  " + smoke.stderr.strip().splitlines()[0])


def _print_document_lines(docs, all_results):
    """One line per document; the failing (doc, geometry, shape) triples and how many renders held a recorded verdict."""
    bad, recorded = [], 0
    for doc, results in zip(docs, all_results):
        line, held = _doc_summary(doc, results)
        print(line)
        recorded += held
        bad += [(doc, geometry, shape) for geometry, shape, ok in results if not ok]
    return bad, recorded


def _report_failures(run, wasm, bad, plugin):
    """The failing renders listed, then each failing document again verbosely, so the artefact carries the diff rather than only the count."""
    print()
    print("what differs, with the diff above:")
    for doc, geometry, shape in bad:
        print(f"  {rel(doc)} at {geometry} {shape}")
    for failed in sorted({doc for doc, _, _ in bad}):
        print()
        print(f"--- {rel(failed)}")
        diff_doc(run, wasm, failed,
                 [(geometry, shape) for doc, geometry, shape in bad if doc == failed], plugin=plugin)


def cmd_check(a):
    """The whole of it, for CI: it builds for 32 bits, then it renders.

    Two questions, in the order in which they are cheap. The build is the one
    that fails on a type: everything under panel/main and every LVGL source
    is compiled where a pointer, a long and a size_t are the target's width,
    so a struct sized from them or a cast through an integer is arithmetic
    nobody has to remember to check. The render is the one that fails on
    behaviour: the same document, the same driver file, two word sizes, and
    the tree dump and the PNG have to be the same bytes.

    What a difference here means is not "wasm is wrong". It means the two
    builds disagree, and the 32-bit one is the one the panel runs.
    """
    t0 = time.time()
    wasm, run = build_both(a.plugin)
    t_build = time.time() - t0

    _smoke_load(run, wasm)

    print()
    cmd_abi(a)
    print()

    docs = documents(a.examples)
    if not docs:
        raise Refused("no .lumi.json documents found under lumilang/ or "
                      "plugin/plugins/")
    geometries = [g for g in SHIPPED
                  if not a.size or g[0] in a.size.split(",")]
    t1 = time.time()
    all_results = _render_all_docs(run, wasm, docs, geometries, a.plugin)
    bad, recorded = _print_document_lines(docs, all_results)
    t_render = time.time() - t1

    total = len(docs) * len(geometries)
    print()
    print(f"{total - len(bad) - recorded} of {total} renders byte-identical on wasm32 "
          f"and on this host, {recorded} the verdict WORD_SIZE_VERDICTS records "
          f"({len(docs)} documents x {len(geometries)} geometries)")
    print(f"build {t_build:.1f}s, render {t_render:.1f}s, "
          f"{time.time() - t0:.1f}s in all")
    if bad:
        _report_failures(run, wasm, bad, a.plugin)
        return 1
    return 0


# The docs' RAM reading against lvglcmp's for the same document and state: the
# wasm renderer's own count of a streamed document (cmp_heap.c) and the host's
# count of that document with its text taken off (suite.py's ram_doc_*). wasm32
# words are four bytes and the host's eight, and the streamed path adds its
# parser, so the tolerance grows as the node shrinks. Measured with the 4-byte
# node: heatpump live 6,128 against 4,991 (+23%), peak 8,101 against 8,280;
# clock-face live 1,627 against 1,898. 25% covers both.
RAM_EXAMPLES = ("example-heatpump", "example-clock-face")
RAM_TOLERANCE = 0.25


def _lumilang_report(argv):
    """One render's @@LUMILANG line as a dict; {} when it did not render."""
    import json
    r = subprocess.run(argv, text=True, capture_output=True)
    m = re.search(r"^@@LUMILANG (\{.*\})$", r.stdout, re.M)
    if r.returncode or not m:
        print(r.stderr.strip()[-300:])
        return {}
    return json.loads(m.group(1))


def cmd_ram(a):
    import json
    figures = json.loads((LVGLCMP / "baseline.json").read_text())["figures"]
    scenarios = {s["id"]: s for s in
                 json.loads((LVGLCMP / "scenarios.json").read_text())["scenarios"]}
    wasm, run = build_module(), build_runner()
    bad = 0
    for sid in RAM_EXAMPLES:
        sc = scenarios[sid]
        doc = libdoc.resolved_path(ROOT / sc["doc"], BUILD)   # lowered as a panel is sent it, as lvglcmp's argv_for reads it
        argv = [str(run), "--dir", str(ROOT), "--dir", str(BUILD), "--", str(wasm),
                "--size", "480x320", "--no-tree", "--doc", str(doc)]
        got = _lumilang_report(argv + (["--state", sc["state"]] if sc.get("state") else []))
        for mine, theirs in (("heap_live", "ram_doc_live"), ("heap_peak", "ram_doc_peak")):
            want = figures.get(f"{sid}/lumilang/{theirs}")
            have = got.get(mine)
            ok = want and have is not None and abs(have - want) <= RAM_TOLERANCE * want
            bad += not ok
            print(f"{'ok  ' if ok else 'FAIL'} {sid:22s} {mine:9s} {have!s:>7} wasm32, "
                  f"{want!s:>7} lvglcmp {theirs} (±{RAM_TOLERANCE:.0%})")
    return int(bad > 0)


def cmd_diff(a):
    """One document, rendered here and through harness.py, and compared.

    Same source, two targets, same output, or the difference is a finding.
    `check` is this over every document in the tree; this is the one you run
    while you are looking at a single screen.
    """
    wasm, run = build_both(a.plugin)
    geometries = [(geo, "round" if geo == "466x466" and a.shape == "auto"
                   else ("rect" if a.shape == "auto" else a.shape))
                  for geo in a.size.split(",")]
    res = diff_doc(run, wasm, Path(a.doc).resolve(), geometries,
                   plugin=a.plugin, scale=a.scale, tick=a.tick, seed=a.seed)
    return 0 if all(ok for _, _, ok in res) else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="compile the module and the runner")
    b.add_argument("--depth", type=int, default=None,
                   help="build the full-colour-depth reference module "
                        "(32 = XRGB8888, no quantisation) instead of the "
                        "real render.wasm; a real target is always 16")
    b.add_argument("--density", type=int, default=1, choices=(1, 2),
                   help="2: render-2x.wasm, the --density 2 module (lumilang.h's LUMILANG_DENSITY)")
    b.add_argument("--frame-list", action="store_true", help="render-list.wasm: every draw kept for a page's WebGL2 (lumilang/frame_list/webgl/, CAP-15)")
    b.add_argument("--debug", action="store_true",
                   help="render-debug.wasm: with tools/lumilangdump's UI-65 judgements")
    b.set_defaults(fn=cmd_build)
    r = sub.add_parser("render", help="render one document under WAMR")
    r.add_argument("doc")
    r.add_argument("--size", default="320x240")
    r.add_argument("--dpi", type=int, default=150)
    r.add_argument("--shape", default="rect")
    r.add_argument("--nav", default="gesture")
    r.add_argument("--scale", type=float, default=1.0)
    r.add_argument("--density", type=int, default=1, choices=(1, 2))
    r.add_argument("--tick", type=int, default=1000)
    r.add_argument("--seed", type=int, default=1)
    r.add_argument("--state")
    r.add_argument("--png")
    r.add_argument("--no-tree", action="store_true")
    r.add_argument("--depth", type=int, default=None,
                   help="render through the full-colour-depth reference "
                        "module instead of the real one (see build --depth)")
    r.set_defaults(fn=cmd_render)
    d = sub.add_parser("diff", help="render a document both ways and compare")
    d.add_argument("doc")
    d.add_argument("--plugin", default="clock-faces",
                   help="harness.py render needs a set to compose even for "
                        "--doc, which renders no plugin; any resolvable id "
                        "does and this one has no capabilities")
    d.add_argument("--size", default="320x240,480x320,466x466")
    d.add_argument("--shape", default="auto")
    d.add_argument("--scale", type=float, default=1.0)
    d.add_argument("--tick", type=int, default=1000)
    d.add_argument("--seed", type=int, default=1)
    d.set_defaults(fn=cmd_diff)
    s = sub.add_parser("size", help="where the bytes went")
    s.set_defaults(fn=cmd_size)
    c = sub.add_parser("check", help="every document, both word sizes; "
                                     "this is the CI entry point")
    c.add_argument("--plugin", default="clock-faces",
                   help="the set harness.py render composes around a --doc")
    c.add_argument("--size", default="",
                   help="restrict to these geometries (default: every panel "
                        "in lumilang/TOUCH.md section 13)")
    c.add_argument("--examples", type=str.split, help="space-separated lumilang/examples names to render (default: all; CI-12)")
    c.set_defaults(fn=cmd_check)
    ram = sub.add_parser("ram", help="the docs' heap reading against lvglcmp's, "
                         "for two examples")
    ram.set_defaults(fn=cmd_ram)
    ab = sub.add_parser("abi", help="pointer, long, size_t and uint32_t, "
                                    "per compiler on this machine")
    ab.set_defaults(fn=cmd_abi)
    a = ap.parse_args()
    try:
        return a.fn(a)
    except Refused as e:
        print(f"\nrefused: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
