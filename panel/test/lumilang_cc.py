"""Compile-and-run for the lumilang host tests, which differ only in their own
translation unit and are otherwise one cc line.

Each source compiles to an object kept in a cache and reused while it, every
header it read and its flags are byte-identical, so the eight steps that share
these sources (#1252) compile lumilang.c once. An object only enters the cache
through a -Wall -Wextra -Werror compile that passed.

lumilang.c reads its document through luminode (FMT-2), so the parser and the two
generated tables build with it. theme/lumilang_theme.c is the real thing rather
than a stub: it is portable C with no LVGL in it, so lumilang_token() answers
from the real UI-11 derivation.

A test run with `records` links the records build (LUMILANG_RECORDS=1) over the real
host LVGL instead (lumilang_records_rig.h); its objects key on that flag set, so the
two builds never share one.

@req CI-19
"""
import hashlib
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from functools import lru_cache
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CC and lwjson_dir only

MAIN = ROOT / "panel" / "main"
ENGINE = ROOT / "lumilang" / "engine"
PORT_HOST = ROOT / "lumilang" / "ports" / "host"

INCLUDES = [
    HERE / "lvmock",                    # lvgl.h, before anything else
    MAIN,
    ROOT / "lumilang" / "include",
    ENGINE / "generated",
    ENGINE,
    PORT_HOST,
    ROOT / "plugin" / "host" / "shim",  # esp_err.h and esp_log.h, IDF's numbers
    ROOT / "panel" / "components" / "plug" / "include",
]

WARN = ["-Wall", "-Wextra", "-Werror"]
EXTS = (".o", ".d", ".sum")


# What either build links beside lumilang.c.
ENGINE_SOURCES = [
    ENGINE / "luminode.c",
    ENGINE / "luminode_merge.c",
    PORT_HOST / "lumilang_port_host.c",
    MAIN / "plug_doc.c",
    ENGINE / "generated" / "lumilang_words.c",
    ENGINE / "generated" / "lumilang_value.c",
]


def sources(test_source, records=False):
    """The panel sources a lumilang host test links, ahead of its own `test_source`; with `records`, the records
    build's over the real host LVGL (whose library run() links)."""
    if records:
        return [HERE / test_source, HERE / "lumilang_records_rig.c", HERE / "lvmock" / "esp_stub.c", ENGINE / "lumilang.c",
                ENGINE / "lumilang_dump.c", *ENGINE_SOURCES, *harness.theme_sources()]
    return [
        HERE / test_source,
        HERE / "lvmock" / "lv_mock.c",
        HERE / "lvmock" / "lumilang_fonts_stub.c",
        HERE / "lvmock" / "esp_stub.c",
        ENGINE / "lumilang.c",
        *ENGINE_SOURCES,
        ENGINE / "theme" / "lumilang_theme.c",
        ENGINE / "theme" / "lumilang_motion.c",
        ENGINE / "theme" / "lumilang_route.c",
    ]


@lru_cache(maxsize=None)
def _cc_id():
    return subprocess.run([harness.CC, "--version"], capture_output=True, text=True, check=True).stdout


def _cache():
    """$RUNNER_TEMP is per CI job, so a job starts cold; a lab keeps its cache in /tmp."""
    root = os.environ.get("LUMILANG_CC_CACHE") or os.environ.get("RUNNER_TEMP") or tempfile.gettempdir()
    path = Path(root) / f"lumilang-cc-{os.getuid()}"
    path.mkdir(parents=True, exist_ok=True)
    return path


def _digest(dep):
    """One hash over the files a compile read, from the .d file it wrote."""
    h = hashlib.sha256()
    for f in dep.read_text().replace("\\\n", " ").split(":", 1)[1].split():
        h.update(Path(f).read_bytes())
    return h.hexdigest()


def _object(src, flags):
    """`src` as an object built with `flags`, from the cache while nothing it read has changed."""
    cache = _cache()
    tag = hashlib.sha256("\0".join([_cc_id(), str(src), *flags]).encode()).hexdigest()[:24]
    obj, dep, seal = (cache / f"{tag}{ext}" for ext in EXTS)
    try:
        if obj.exists() and seal.read_text() == _digest(dep):
            return obj
    except (OSError, IndexError):
        pass
    mine = cache / f"{tag}.{os.getpid()}"
    try:
        subprocess.run([harness.CC, *flags, "-MMD", "-MF", f"{mine}.d", "-c", "-o", f"{mine}.o", str(src)], check=True)
        Path(f"{mine}.sum").write_text(_digest(Path(f"{mine}.d")))
        for ext in EXTS:  # the seal last: a reader that sees it sees both
            os.replace(f"{mine}{ext}", cache / f"{tag}{ext}")
    finally:
        for ext in EXTS:
            Path(f"{mine}{ext}").unlink(missing_ok=True)
    return obj


# The head of a node script that writes component documents out: `expand` is lumilangexpand.js's, `core` the types the schema names.
EXPAND_JS = """import fs from "node:fs";
import { expand } from "@lumilang/check/lumilangexpand";
import { lumilangSchema } from "@lumilang/check/data";
const core = new Set(lumilangSchema.$defs.node.properties.type.enum);
"""


def node(script, *args):
    """The ES module text `script` run by node from the repo root over `args`; what it printed."""
    return subprocess.run(["node", "--input-type=module", "-e", script, *map(str, args)], cwd=ROOT, check=True,
                          stdout=subprocess.PIPE, text=True).stdout


def tmpdir(prefix):
    """A fresh scratch directory for a test to write into."""
    return Path(tempfile.mkdtemp(prefix=prefix))


def example_docs():
    """Every lumilang/examples document that uses components or a library."""
    return sorted(f for f in (ROOT / "lumilang" / "examples").glob("*/*.lumi.json")
                  if '"components"' in f.read_text() or '"use"' in f.read_text())


def resolved_docs(docs, tmp):
    """`docs` with each `use` inlined, as the panel receives them (FMT-5), written under tmp/lib."""
    sys.path.insert(0, str(ROOT / "lumilang"))
    import libdoc
    (tmp / "lib").mkdir(exist_ok=True)
    return libdoc.resolved_paths(docs, tmp / "lib")


def object_flags(cflags, records=False):   # namecheck: ok cflags is the compiler's word, every driver passes it by name
    """The compile line's flags; an -O in `cflags` replaces -O1. A -Wl, flag is the link's alone and stays out of the
    object's key, so the serial test_lumilang_algo step (--wrap) leaves lumilang.c compiled for every parallel step after it,
    not one compile each. `records`: the records build's, the real LVGL's headers in place of the fake's."""
    # -ffp-contract=off as the ESP-IDF port compiles lumilang.c: no fused multiply-add, one float answer everywhere (FMT-30)
    flags = [*WARN, "-O1", "-ffp-contract=off", *(flag for flag in cflags if not flag.startswith("-Wl,"))]
    if records:
        # lvmock declares no deprecation; the real headers deprecate lv_obj_add_flag and kin, called by the object path alone
        return [*flags, "-DLUMILANG_RECORDS=1", "-Wno-deprecated-declarations", *(f"-I{path}" for path in INCLUDES if path.name != "lvmock"),
                f"-I{harness.lwjson_dir()}", f"-I{harness.mdi_dir()}", *harness.lv_flags()]
    return flags + [f"-I{path}" for path in INCLUDES] + [f"-I{harness.lwjson_dir()}"]


def run(name, doc, env=None, cflags=(), records=False):   # namecheck: ok cflags, as object_flags
    """Build `name`.c with the panel and run it; `env` overlays the child's,
    `cflags` are added to the compile line (a -Wl, flag to the link alone), `records` builds it on the records build.
    None: argv asked for help or `--where`, which it printed instead, so the caller has nothing to check."""
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(doc)
        return None

    srcs = sources(f"{name}.c", records)
    if "--where" in args:
        print(f"cc     {harness.CC}")
        for s in srcs:
            print(f"src    {s}")
        return None

    flags = object_flags(cflags, records)
    link = []
    if records:
        library = harness.build_lvgl(quiet=True)
        link = [str(library), f"-Wl,-rpath,{library.parent}"]
    try:
        with ThreadPoolExecutor(min(8, os.cpu_count() or 1)) as pool:
            objs = list(pool.map(lambda s: _object(s, flags), srcs))
    except subprocess.CalledProcessError as e:
        return e.returncode
    out = Path(tempfile.mkdtemp(prefix=f"{name}-")) / name
    build = subprocess.run([harness.CC, *cflags, "-o", str(out), *map(str, objs), *link, "-lm"])
    if build.returncode:
        return build.returncode

    proc = subprocess.run([str(out)], env=dict(os.environ, **(env or {})))
    if "--keep" in args:
        print(f"binary kept at {out}")
    elif out.exists():
        out.unlink()
        os.rmdir(out.parent)
    return proc.returncode


def case_file(tmp, lines):
    """The `cases` file test_lumilang_templates.c reads, a `template|written out|state0|state1` line per case; its path."""
    (tmp / "cases").write_text("\n".join(lines) + "\n")
    return str(tmp / "cases")


def run_then(name, doc, compare, env=None, cflags=(), records=False):   # namecheck: ok cflags, as object_flags
    """run() `name`.c, then `compare()` (the failures it found); the exit code, 0 only if both passed.
    Help and `--where` print and compare nothing."""
    code = run(name, doc, env, cflags, records)
    return 0 if code is None else code or int(bool(compare()))
