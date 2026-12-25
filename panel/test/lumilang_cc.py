"""Compile-and-run for the lumilang host tests, which differ only in their own
translation unit and are otherwise one cc line.

Each source compiles to an object kept in a cache and reused while it, every
header it read and its flags are byte-identical, so the eight steps that share
these sources (#1252) compile lumilang.c once. An object only enters the cache
through a -Wall -Wextra -Werror compile that passed. A test's own -D and -I flags
reach its source, lumilang.c and any source whose files name one of its macros; the
rest (theme faces, parser, rig) is one object for every test.

lumilang.c reads its document through luminode (FMT-2), so the parser and the two
generated tables build with it. theme/lumilang_theme.c is the real thing rather
than a stub: it is portable C with no LVGL in it, so lumilang_token() answers
from the real UI-11 derivation.

A test run with `records` links the records build (LUMILANG_RECORDS=1) over the real
host LVGL instead (lumilang_records_rig.h); its objects key on that flag set, so the
two builds never share one. LVGL 9.6 deprecates calls the object path still makes:
such a compile passes only if its deprecation warnings are exactly the rows of
lumilang_cc_deprecated.tsv for the files it read (file, function, call, count), and a
row whose call is gone fails it too, so each row leaves with its deletion step.

    python3 panel/test/lumilang_cc.py records    the records build every records driver without a -D or -I flag of its
                                              own links, compiled into the cache with the host LVGL; CI runs it once
                                              before the records steps, which then compile only their drivers

@req CI-19
"""
import argparse
import collections
import hashlib
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from functools import lru_cache
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CC and LwJSON only

MAIN = ROOT / "panel" / "main"
ENGINE = ROOT / "lumilang" / "engine"
PORT_HOST = ROOT / "lumilang" / "ports" / "host"

INCLUDES = [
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
# A records compile lets LVGL's deprecations through only to be held to DEPRECATED's rows.
LISTED = "-Wno-error=deprecated-declarations"
DEPRECATED = HERE / "lumilang_cc_deprecated.tsv"
WARNED_CALL = re.compile(r"^(?P<file>[^:\s]+):\d+:\d+: warning: '(?P<call>lv_\w+)' is deprecated")
FUNCTION = re.compile(r"^(?P<file>[^:\s]+): In function '(?P<function>[^']+)':")


# What either build links beside lumilang.c.
ENGINE_SOURCES = [
    ENGINE / "luminode.c",
    ENGINE / "luminode_merge.c",
    PORT_HOST / "lumilang_port_host.c",
    MAIN / "plug_doc.c",
    ENGINE / "lumibundle.c",
    PORT_HOST / "lumibundle_host.c",
    ENGINE / "generated" / "lumilang_words.c",
    ENGINE / "generated" / "lumilang_value.c",
]


def records_sources():
    """What every records driver links beside its own source and the host LVGL library."""
    return [HERE / "lumilang_records_rig.c", HERE / "esp_stub.c", ENGINE / "lumilang.c", ENGINE / "lumilang_dump.c",
            *ENGINE_SOURCES, harness.lwjson_source(), *harness.theme_sources()]


def sources(test_source, records=False):
    """The panel sources a lumilang host test links, ahead of its own `test_source`; with `records`, the records
    build's over the real host LVGL (whose library run() links)."""
    if records:
        return [HERE / test_source, *records_sources()]
    return [
        HERE / test_source,
        HERE / "lvmock" / "lv_mock.c",
        HERE / "lvmock" / "lumilang_fonts_stub.c",
        HERE / "esp_stub.c",
        ENGINE / "lumilang.c",
        *ENGINE_SOURCES,
        harness.lwjson_source(),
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


def _read_files(dependency_file):
    """The files a compile read, from the .d file it wrote."""
    return dependency_file.read_text().replace("\\\n", " ").split(":", 1)[1].split()


def _digest(dep):
    """One hash over the files a compile read."""
    h = hashlib.sha256()
    for path in _read_files(dep):
        h.update(Path(path).read_bytes())
    return h.hexdigest()


def _names_any(dependency_file, macros):
    """Whether a file the compile read names one of `macros`."""
    return any(macro.encode() in Path(path).read_bytes() for path in _read_files(dependency_file) for macro in macros)


def _relative(path):
    return os.path.relpath(Path(path).resolve(), ROOT)


def _warned_calls(stderr):
    """{(file, function, call): count} of the LVGL deprecation warnings in a compile's C-locale stderr."""
    found, function = collections.Counter(), ""
    for line in stderr.splitlines():
        if match := FUNCTION.match(line):
            function = match["function"]
        elif match := WARNED_CALL.match(line):
            found[(_relative(match["file"]), function, match["call"])] += 1
    return found


def _unlisted(stderr, dependency_file):
    """What the compile's deprecations and DEPRECATED's rows for the files it read disagree on, one line each."""
    read = {_relative(path) for path in _read_files(dependency_file)}
    rows = [line.split("\t") for line in DEPRECATED.read_text().splitlines()[1:] if line]
    listed = collections.Counter({(file, function, call): int(count) for file, function, call, count, _ in rows
                                  if file in read})
    found = _warned_calls(stderr)
    return ([f"{' '.join(key)} x{count}: deprecated in LVGL 9.6, not in {DEPRECATED.name}"
             for key, count in (found - listed).items()]
            + [f"{' '.join(key)} x{count}: in {DEPRECATED.name}, no longer compiled: drop its row"
               for key, count in (listed - found).items()]
            + [f"{row[0]}: in {DEPRECATED.name}, no such file: drop its rows" for row in rows if not (ROOT / row[0]).exists()])


def _shared_object(source, flags, private):
    """`source` built with `flags` less a test's `private` ones, one object for every test, unless a file it read names
    one of their macros; then with them all."""
    macros = [flag[2:].split("=", 1)[0] for flag in private if flag.startswith("-D")]
    shared = list(flags)
    for flag in private:   # one copy each: a test's -I may name a directory the base flags name too
        shared.remove(flag)
    made = _object(source, shared)
    return _object(source, flags) if _names_any(made.with_suffix(".d"), macros) else made


def _compile(src, flags, mine):
    """`src` compiled to `mine`.o and .d; a failure raises, and so do deprecations with LISTED other than the listed."""
    command = [harness.CC, *flags, "-MMD", "-MF", f"{mine}.d", "-c", "-o", f"{mine}.o", str(src)]
    done = subprocess.run(command, capture_output=True, text=True, env=dict(os.environ, LC_ALL="C"))
    wrong = _unlisted(done.stderr, Path(f"{mine}.d")) if LISTED in flags and not done.returncode else []
    if done.returncode or wrong:
        sys.stderr.write(done.stderr if done.returncode else "".join(f"{_relative(src)}: {line}\n" for line in wrong))
        raise subprocess.CalledProcessError(done.returncode or 1, command)
    sys.stderr.write("" if LISTED in flags else done.stderr)


def _object(src, flags):
    """`src` as an object built with `flags`, from the cache while nothing it read has changed."""
    cache = _cache()
    listed = [DEPRECATED.read_text()] if LISTED in flags else []   # a changed list judges every object again
    tag = hashlib.sha256("\0".join([_cc_id(), str(src), *flags, *listed]).encode()).hexdigest()[:24]
    obj, dep, seal = (cache / f"{tag}{ext}" for ext in EXTS)
    try:
        if obj.exists() and seal.read_text() == _digest(dep):
            return obj
    except (OSError, IndexError):
        pass
    mine = cache / f"{tag}.{os.getpid()}"
    try:
        _compile(src, flags, mine)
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
    object's key, so a driver linked with --wrap (test_lumilang_oom) reuses the lumilang.c the records step compiled,
    not one compile each. `records`: the records build's over the real LVGL's headers, with the test seams
    (LUMILANG_TEST_HOOKS) the render harness leaves out."""
    # -ffp-contract=off as the ESP-IDF port compiles lumilang.c: no fused multiply-add, one float answer everywhere (FMT-30)
    flags = [*WARN, "-O1", "-ffp-contract=off", *(flag for flag in cflags if not flag.startswith("-Wl,"))]
    if records:
        return [*flags, "-DLUMILANG_RECORDS=1", "-DLUMILANG_TEST_HOOKS=1", LISTED, *(f"-I{path}" for path in INCLUDES),
                f"-I{harness.lwjson_dir()}", f"-I{harness.mdi_dir()}", *harness.lv_flags()]
    return [*flags, *(f"-I{path}" for path in INCLUDES), f"-I{harness.lwjson_dir()}"]


def _built(build, paths):
    """`build` of each source path, eight at a time; a failed compile raises CalledProcessError."""
    with ThreadPoolExecutor(min(8, harness.JOBS)) as pool:
        return list(pool.map(build, paths))


def build_records():
    """records_sources() and the host LVGL built into the cache, as run() builds them for a driver whose own flags
    are link flags or none; the compile's exit code."""
    harness.build_lvgl(quiet=True)
    flags = object_flags((), records=True)
    try:
        _built(lambda source: _object(source, flags), records_sources())
    except subprocess.CalledProcessError as error:
        return error.returncode
    return 0


def run(name, doc, env=None, cflags=(), records=False, extra=(), source=None, arguments=()):   # namecheck: ok cflags, as object_flags
    """Build `name`.c with the panel and run it; `env` overlays the child's,
    `cflags` are added to the compile line (a -Wl, flag to the link alone), `records` builds it on the records build,
    `extra` (source, its own flags) pairs are compiled and linked beside them, `source` is another path to build under
    that name and `arguments` what the program is run with.
    None: argv asked for help or `--where`, which it printed instead, so the caller has nothing to check."""
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(doc)
        return None

    srcs = sources(source or f"{name}.c", records)
    if "--where" in args:
        print(f"cc     {harness.CC}")
        for s in srcs:
            print(f"src    {s}")
        return None

    flags = object_flags(cflags, records)
    private = [flag for flag in cflags if flag.startswith(("-D", "-I"))]

    def build(source):
        own = source in (srcs[0], ENGINE / "lumilang.c") or not private
        return _object(source, flags) if own else _shared_object(source, flags, private)

    link = []
    if records:
        library = harness.build_lvgl(quiet=True)
        link = [str(library), f"-Wl,-rpath,{library.parent}"]
    try:
        objects = _built(build, srcs) + _built(lambda pair: _object(pair[0], [*flags, *pair[1]]), list(extra))
    except subprocess.CalledProcessError as error:
        return error.returncode
    out = Path(tempfile.mkdtemp(prefix=f"{name}-")) / name
    linked = subprocess.run([harness.CC, *cflags, "-o", str(out), *map(str, objects), *link, "-lm"])
    if linked.returncode:
        return linked.returncode

    finished = subprocess.run([str(out), *arguments], env=dict(os.environ, **(env or {})))
    if "--keep" in args:
        print(f"binary kept at {out}")
    elif out.exists():
        out.unlink()
        os.rmdir(out.parent)
    return finished.returncode


def case_file(tmp, lines):
    """The `cases` file test_lumilang_templates.c reads, a `template|written out|state0|state1` line per case; its path."""
    (tmp / "cases").write_text("\n".join(lines) + "\n")
    return str(tmp / "cases")


def run_then(name, doc, compare, env=None, cflags=(), records=False):   # namecheck: ok cflags, as object_flags
    """run() `name`.c, then `compare()` (the failures it found); the exit code, 0 only if both passed.
    Help and `--where` print and compare nothing."""
    code = run(name, doc, env, cflags, records)
    return 0 if code is None else code or int(bool(compare()))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=["records"], help="compile the records build the records drivers share")
    parser.parse_args()
    sys.exit(build_records())
