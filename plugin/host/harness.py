#!/usr/bin/env python3
# @req PLG-21
# @req PLG-20
# @req PLG-30
"""
harness — build and run a plugin on this machine, in seconds.

The emulator is the only thing that can say a set links for the target, fits
the flash budget, boots and drives real capabilities. It is a bad place to
find out that a parser mishandles an empty string. Between an edit and that
answer sits an ESP-IDF configure, a cross compile of the whole system, a link
and a QEMU boot, and no amount of caching makes that an inner loop.

So there are two cheaper tiers here and the emulator keeps the third.

  tier 1  the plugin's own code, compiled with cc against the real plugin
          runtime and fake capabilities. No LVGL, no rendering, no emulator.
          Tens of milliseconds. This is where parsing, decisions and the JSON
          a view() builds get tested.

  tier 2  the same plugin objects linked against the real LVGL - configured
          from the target's own CONFIG_LV_* block - and the real lumilang.c,
          drawing into memory. Produces a PNG and the same @@W widget-tree
          dump `espsim tree` emits, so assertions move between the tiers
          unchanged. About a second. Renders one document at as many panel
          geometries as you name, which the emulator cannot do at all.

  tier 2b the operating system, booted. `harness.py os` compiles panel/main/
          unchanged against the same shims, a board answering board.h out of
          a framebuffer, and the platform doubles in plugin/host/platform/ -
          NVS, Wi-Fi, OTA and time. app_main() runs, in its own order, and
          what ends up on the screen comes out as the same PNG and @@W tree
          dump `render` writes. Seconds, in a tinylab, with no ESP-IDF, no
          QEMU and no X.

  tier 3  espsim. Unchanged, and still the only tier whose answer is about the
          product.

What none of this can catch is in plugin/host/README.md, and it is not a short
list. Read it before trusting a green run.

    harness.py doctor
    harness.py list
    harness.py test [plugin...]
    harness.py render <plugin> --size 320x240,466x466 --png /tmp/calc
    harness.py os --size 320x240 --png /tmp/os --dump /tmp/os
"""

import argparse
import concurrent.futures
import functools
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import textwrap
import threading
import time
from pathlib import Path

HOST = Path(__file__).resolve().parent
ROOT = HOST.parent.parent
CHECKOUT = f"{ROOT}{os.sep}"   # a file under it is judged by its bytes (_fingerprints)
sys.path.insert(0, str(ROOT / "plugin"))
sys.path.insert(0, str(ROOT / "lumilang"))
sys.path.insert(0, str(ROOT / "tools"))
from labcpu import cpu_quota  # noqa: E402
sys.path.insert(0, str(ROOT / "tools" / "lumilangpack"))
import packdocument                                         # noqa: E402
sys.path.insert(0, str(HOST))
sys.path.insert(0, str(ROOT / "panel" / "main" / "patches"))
import fetchdep                                             # noqa: E402
import firmware_headers                                     # noqa: E402
import host_seam                                            # noqa: E402
import lvconf                                                # noqa: E402
import lvglpatch                                             # noqa: E402
import panelformat                                           # noqa: E402
import plugc                                                # noqa: E402

PANEL_MAIN = ROOT / "panel" / "main"
ENGINE = ROOT / "lumilang" / "engine"     # the LumiLang engine's sources (sources.cmake lists them)
WEB = ROOT / "lumilang-engine" / "web"      # its browser build: the tier-2 driver, the 2x faces and the WASI host live there
LUMILANG_INCLUDE = ROOT / "lumilang" / "include"
PORT_HOST = ROOT / "lumilang" / "ports" / "host"   # the engine's host port (FMT-12): every host build links it
PORT_HOST_SRC = PORT_HOST / "lumilang_port_host.c"
ENGINE_INCS = [LUMILANG_INCLUDE, ENGINE / "generated", ENGINE, PORT_HOST]   # what a build that compiles or includes the engine adds
NUMBER_HOST = [HOST / "python_number_host.c", ENGINE / "theme" / "lumilang_theme.c"]   # LumiLang's numbers with no renderer, and the theme's square root they call (PLG-176)
LUMILANGDUMP_SRC = ROOT / "tools" / "lumilangdump" / "lumilangdump.c"   # internal builds only (UI-65)


def debug_modules():
    """$PANEL_DEBUG_MODULES (os.pathsep-separated, from the checkout root): internal-only C sources linked wherever
    tools/lumilangdump is (render --lumilangdump, render-debug.wasm, plugc's dump builds), never into anything shipped. @req WEB-22"""
    mods = [(ROOT / p).resolve() for p in os.environ.get("PANEL_DEBUG_MODULES", "").split(os.pathsep) if p]
    if missing := [str(m) for m in mods if not m.is_file()]:
        raise plugc.Refused(f"PANEL_DEBUG_MODULES: no such file {', '.join(missing)}")
    return mods


def debug_flags(srcs):
    """The seams lumilang.c opens for internal sources (LUMILANG_DEBUG_HOOKS), only when there are any."""
    return ["-DLUMILANG_DEBUG_HOOKS=1"] if srcs else []


def lumilangdump_opt(a, name):
    """render --lumilangdump: (build name, extra sources)."""
    if not getattr(a, "lumilangdump", False):
        return name, []
    mods = debug_modules()
    tag = "-" + hashlib.sha1("\0".join(map(str, mods)).encode()).hexdigest()[:8] if mods else ""
    return name + "-lumilangdump" + tag, [LUMILANGDUMP_SRC] + mods
PLUG = ROOT / "panel" / "components" / "plug"
JSON_STREAM = ROOT / "panel" / "components" / "json_stream"   # PLG-59: plugins read JSON with it
HEX_TEXT = ROOT / "panel" / "components" / "hex_text"   # PLG-170: plugins and the panel convert hex with it
IMAGE_DECODE = ROOT / "panel" / "components" / "image_decode"   # HW-185: the JPEG header probe; no decoder on a host
READING = ROOT / "panel" / "components" / "reading"     # DEV-67 PLG-184: the panel's readings, a plugin's among them
# panel/main/plug_requires.c (@req PLG-47) is unconditional in PANEL_SRCS -
# no ESP_PLATFORM guard, deliberately, so this tier compiles it too - and it
# includes pluginfs.h. Nothing else the OS tier builds needs PluginFS's own
# allocator (panel_plug_mqtt.c and pluginfs_esp_selftest.c both stay
# ESP_PLATFORM-gated to nothing here), so this is added only to compose_os()'s
# own include list below, not to compose()'s (tier 2's plugin test harness).
PLUGINFS_INCLUDE = ROOT / "panel" / "components" / "pluginfs" / "include"
PLUGINFS_SRC = ROOT / "panel" / "components" / "pluginfs" / "pluginfs.c"
# The fingerprint module panel/main shares with the probe (HW-34).
BOARD_FP = ROOT / "components" / "board_fp"
BOARD_IO = ROOT / "components" / "board_io"
# PLG-43's own host-memory backend, used the same way panel/test/test_pluginfs.py
# already does - not a second mock, just this driver's own reason to reach it.
PLUGINFS_MOCK_SRC = ROOT / "panel" / "test" / "pluginfs_mock.c"
PLUGINFS_MOCK_INCLUDE = ROOT / "panel" / "test"
CAPS = ROOT / "plugin" / "caps"
PLUGINS = ROOT / "plugin" / "plugins"
BUILD = HOST / "build"
PLATFORM = HOST / "platform"
BINDINGS = PLATFORM / "bindings.json"
IDF = Path(os.environ.get("IDF_PATH", "/opt/esp/idf"))

# WAMR for this machine, which tools/wasmsim runs render.wasm in; the seed-wamr initContainer builds it at tools/wasmsim/wamr.yml's pin.
WAMR = Path(os.environ.get("WAMR_HOST", "/opt/wamr"))


# --------------------------------------------------------------------------
# host dependencies that sit in more than one place
# --------------------------------------------------------------------------
#
# A Dep keeps its whole candidate list rather than collapsing to the winner,
# because a refusal and `doctor` both have to name every place looked in.
# Collapsed, they name only the last candidate tried, and a missing
# dependency reads as an absent one rather than an unfetched one (#709).

def env_dir(var):
    """A directory named by an environment variable, or None when unset."""
    v = os.environ.get(var)
    return Path(v) if v else None


class Dep:
    """A host dependency, every place it may sit, and what to do when it is in
    none of them. A candidate is (short name, why this place, Path or None)."""

    def __init__(self, name, candidates, fixes):
        self.name = name
        self.candidates = candidates
        self.fixes = fixes
        # Resolved once: re-resolving per call would let one run compile a
        # dependency's source from one candidate while its headers come from
        # another, the moment a build step fills a directory mid-process.
        self.found = next((p for _, _, p in candidates if p and p.exists()),
                          None)

    @property
    def path(self):
        """Where this is, or the candidate to aim at when it is nowhere - never
        the last fallback that happened to be tried."""
        return self.found or self.candidates[0][2]

    def where(self):
        """The short name of the candidate that answered, if one did."""
        return next((s for s, _, p in self.candidates
                     if self.found and p == self.found), "")

    def report(self, width=72):
        """Where this looked, in order, and what to do. One text, used by both
        the refusal and `doctor`, so the two cannot drift. `doctor` indents
        it, so it passes the width that leaves."""
        out = [f"{self.name} is not on this machine. Looked in, in order:"]
        for i, (short, why, p) in enumerate(self.candidates, 1):
            out.append(f"  {i}. {short}")
            out.append(f"     {p if p else '(unset)'}")
            out += textwrap.wrap(why, width, initial_indent="     ",
                                 subsequent_indent="     ")
        out.append("Any one of these fixes it:")
        for f in self.fixes:
            prose, cmd = f if isinstance(f, tuple) else (f, None)
            out += textwrap.wrap(prose, width, initial_indent="  - ",
                                 subsequent_indent="    ")
            if cmd:
                # Verbatim and unwrapped: a command broken over two lines by
                # the wrapper is one that cannot be pasted, which is most of
                # what this report is for.
                out.append(f"      {cmd}")
        return "\n".join(out)

    def require(self):
        """The directory, or a refusal that says where this looked."""
        if not self.found:
            raise Refused(self.report())
        return self.found


CJSON_PIN = ROOT / "plugin" / "plugins" / "samsung-proto" / "deps" / "cjson.json"   # the host tests' cJSON (PLG-133)


def cjson_pin():
    """The cJSON tag the host tests pin, for the clone line in cJSON's fix list. The same field the os-host-tier
    action reads with sed; empty when the file has moved, which only costs the version."""
    try:
        match = re.search(r'releases/tag/(v[0-9.]+)"', CJSON_PIN.read_text())
        return match.group(1) if match else ""
    except OSError:
        return ""


# Two candidates rather than one because tier 2 has to run in both places it
# is used: a full lab, where the component manager fills managed_components/,
# and a tinylab, which has no ESP-IDF to run it and mounts LVGL instead.
LVGL_DEP = Dep(
    "LVGL",
    (("panel/'s managed component",
      "the copy the firmware compiles; a full lab's component manager "
      "fetches it",
      ROOT / "panel" / "managed_components" / "lvgl__lvgl"),
     ("$LVGL_DIR",
      "a lab's read-only per-node mount, normally /opt/tinylab/lvgl, set at "
      "pod start",
      env_dir("LVGL_DIR"))),
    ("in a lab $LVGL_DIR is set at pod start, so an unset one is the bug: "
     "check `env | grep LVGL_DIR`, and the lab's template for "
     "the mount",
     ("fill panel/managed_components/ from the pin already in the repo. The "
      "export is not optional: idf.py is NOT on a tinylab's PATH without it. "
      "This one step fetches lvgl__lvgl",
      "cd panel && . $IDF_PATH/export.sh && idf.py reconfigure"),
     "point $LVGL_DIR at a checkout of lvgl at the version "
     "panel/main/idf_component.yml pins"))
LVGL = LVGL_DEP.path

# Only host-only test code reads cJSON (host_scenario.c, PLG-133); the firmware reads JSON with json_stream.
CJSON_DEP = Dep(
    "cJSON",
    (("$IDF_PATH's built-in copy",
      "pre-6.0 toolchains only - cJSON left ESP-IDF in 6.0, so on the "
      "pinned IDF this path is never there and its absence says nothing "
      "about whether cJSON is available",
      IDF / "components" / "json" / "cJSON"),
     ("$CJSON_DIR",
      "a checkout of DaveGamble/cJSON, for a tinylab that has composed no "
      "set; this is what .github/workflows/build.yml sets",
      env_dir("CJSON_DIR"))),
    (("fetch the host tests' pin - the shortest route in a tinylab",
      f"export CJSON_DIR=$(python3 tools/fetchdep.py {CJSON_PIN.relative_to(ROOT)})"),
     ("point $CJSON_DIR at a checkout, as .github/workflows/build.yml does",
      f"git clone --depth 1 -b "
      f"{cjson_pin() or '<the tag plugin/plugins/samsung-proto/deps/cjson.json pins>'} "
      f"https://github.com/DaveGamble/cJSON.git /tmp/cjson && "
      f"export CJSON_DIR=/tmp/cjson")))
CJSON = CJSON_DEP.path


def cjson_c():
    """cJSON.c, or a refusal naming every place cJSON was looked for.

    Called wherever this file compiles cJSON rather than merely adding its
    directory to an include path, because only there does an absence stop
    the run - as cc1's "No such file or directory" on one candidate.
    """
    return CJSON_DEP.require() / "cJSON.c"


@functools.cache
def lwjson_dir():
    """LwJSON's include directory, at lumilang/engine/deps/lwjson.json's pin (REG-7)."""
    pin = ENGINE / "deps" / "lwjson.json"
    try:
        return fetchdep.source_dir(pin) / "lwjson" / "src" / "include"
    except fetchdep.FetchError as e:
        raise Refused(f"LwJSON, for lumilang/engine/luminode.c, pinned by {rel(pin)}: "
                      f"{e}\n  fetch it once with: "
                      f"python3 tools/fetchdep.py {rel(pin)}") from None


def lwjson_source():
    """LwJSON's stream parser at the pin: the one copy a build links beside luminode.c and json_stream.c."""
    return lwjson_dir().parent / "lwjson" / "lwjson_stream.c"


@functools.cache
def mdi_dir():
    """images/icons_compiled.c's lumilang_mdi.h, the MDI subset at panel/main/deps/mdi.json's pin (UI-63)."""
    sys.path.insert(0, str(PANEL_MAIN / "images"))
    import mdigen
    try:
        return mdigen.cached(LVGL_DEP.require() / "src" / "libs" / "tiny_ttf")
    except (fetchdep.FetchError, OSError) as e:
        raise Refused(f"the MDI subset for panel/main/images/icons_compiled.c: {e}") from None


@functools.cache
def screens_dir():   # namecheck: ok named as its neighbours lwjson_dir() and mdi_dir()
    """builtin_doc.c's builtin_docs.inc, the panel's own screen documents packed (FMT-31)."""
    sys.path.insert(0, str(PANEL_MAIN / "screens"))
    import screenpack
    try:
        return screenpack.cached()
    except (fetchdep.FetchError, OSError) as error:
        raise Refused(f"the panel's screen documents for panel/main/builtin_doc.c: {error}") from None

CC = os.environ.get("HOSTCC", "cc")
# e.g. `ccache`: the android job sets it, since its widget renders rebuild three variants from a wiped build tree each run (CI-12)
LAUNCH = os.environ.get("CC_LAUNCHER", "").split()
FIXTURES = Path(os.environ.get("FIXTURES", HOST / "fixtures"))
JOBS = int(os.environ.get("HOST_JOBS", cpu_quota()))   # the CPUs this container is granted, not the node's

# -O1 rather than -O0 or -Os. -O0 makes LVGL's rendering slow enough that tier
# 2 stops being a second, and -O2 costs more compile time than it saves at
# these sizes. It is also the level at which gcc's uninitialised-variable
# analysis actually runs, which has found things here.
OPT = os.environ.get("HOST_OPT", "-O1")

WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter"]

# @req PLG-91
# On by default for tier 1: a plugin's own C is what this tier
# exists to test, and a wrong-sized buffer or an out-of-bounds write in it is
# exactly the class of bug a fake capability's fixed-size double never
# exercises hard enough to trip a mere `-Wall`. HOST_SANITIZE=0 turns it off -
# for chasing a sanitizer-only false positive, never to wave off a real one.
# Tier 2/2b (LVGL, the booted OS) are not touched here: they are a different,
# much larger compile - see plugin/test/host_tests.sh for the same default
# applied to the capability-level host tests that file drives.
SANITIZE = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] \
    if os.environ.get("HOST_SANITIZE", "1") != "0" else []
# A tier-1 object-cache directory name suffix, precomputed once rather than
# a per-call ternary: `_stale()` compares source/header fingerprints against a
# cached `.o`, never compile flags, so a build directory that did not
# change with HOST_SANITIZE would reuse yesterday's differently-
# instrumented objects - PLG-91's "never to wave off a real one" depends
# on that not happening by accident.
SANITIZE_TAG = "san" if SANITIZE else "nosan"
# One known, permanent, intentional allocation is suppressed by name
# (LSan's own mechanism, not an in-source annotation) rather than left to
# read as a leak on every run - see the file's own comments for which one
# and why. Empty when SANITIZE is off: nothing to suppress in an
# unsanitized run, and LSAN_OPTIONS with no sanitizer linked in is inert
# anyway, but stating that here rather than relying on it staying so.
SANITIZE_ENV = ({"LSAN_OPTIONS": f"suppressions={HOST / 'lsan-suppressions.txt'}"}
                if SANITIZE else {})


class Refused(Exception):
    pass


def rel(p: Path):
    """A path to print. Relative to the checkout when it is inside it.

    LVGL is not, in a tinylab: one read-only copy is mounted for every lab on
    the node and $LVGL_DIR points at it, which is the whole reason tier 2 runs
    in the cheapest lab there is. `doctor` assumed otherwise and raised
    ValueError before it printed a single check - so the one command whose job
    is to say whether this machine can run the harness could not run in the
    lab the harness is meant to run in. (PLG-30)
    """
    try:
        return p.relative_to(ROOT)
    except ValueError:
        return p


# --------------------------------------------------------------------------
# a very small make
# --------------------------------------------------------------------------

def _fingerprints():
    """A memoised fingerprint per file, empty when missing: one build looks at each header once, however it is spelt."""
    seen = {}

    def fingerprint(path):
        if path not in seen:
            real = os.path.abspath(path)
            if real not in seen:
                try:
                    # Bytes inside the checkout, whose mtimes CI's panel job back-dates (#3135); mtime outside, where LVGL's 20 MB is.
                    seen[real] = (hashlib.blake2b(Path(real).read_bytes(), digest_size=16).hexdigest()
                                  if real.startswith(CHECKOUT) else str(os.stat(real).st_mtime_ns))
                except OSError:
                    seen[real] = ""
            seen[path] = seen[real]
        return seen[path]
    return fingerprint


def _sources_digest(source: Path, dependencies: Path, fingerprint, flags=()):
    """What an object was compiled from: its source, every header gcc's -MMD list names, and `flags`."""
    words = dependencies.read_text().replace("\\\n", " ").split(":", 1)[-1].split()
    lines = [f"{path} {fingerprint(path)}" for path in [str(source), *words]] + [str(flag) for flag in flags]
    return hashlib.blake2b("\n".join(lines).encode(), digest_size=16).hexdigest()


def _stale(object_file: Path, source: Path, dependencies: Path, fingerprint, flags=()):
    if not object_file.exists():
        return True
    try:
        return object_file.with_suffix(".sum").read_text() != _sources_digest(source, dependencies, fingerprint, flags)
    except OSError:
        return True


def _record(object_file: Path, source: Path, dependencies: Path, fingerprint, flags=()):
    """After `object_file` is in place: a .sum written first would vouch for the object it replaces."""
    object_file.with_suffix(".sum").write_text(_sources_digest(source, dependencies, fingerprint, flags))


def kept_objects(cc, units, flags, outdir: Path):
    """(objects, to compile, seal) for (source, stem, extra) units in a tree kept between CI runs; seal() after a
    clean build records the compiler and flags, and each compiled object's sources (a mismatch rebuilds)."""
    outdir.mkdir(parents=True, exist_ok=True)
    st = os.stat(cc)
    extras = {stem: extra for _, stem, extra in units if extra}
    stamp, want = outdir / ".flags", json.dumps([cc, st.st_size, st.st_mtime_ns, flags, extras], default=str)
    same = stamp.exists() and stamp.read_text() == want
    if not same:
        stamp.unlink(missing_ok=True)
    fingerprint, objects, todo = _fingerprints(), [], []
    for source, stem, extra in units:
        object_file, dependencies = outdir / f"{stem}.o", outdir / f"{stem}.d"
        objects.append(object_file)
        if not same or _stale(object_file, source, dependencies, fingerprint):
            object_file.with_suffix(".sum").unlink(missing_ok=True)
            todo.append((source, object_file, dependencies, extra))

    def seal():
        for source, object_file, dependencies, _ in todo:
            _record(object_file, source, dependencies, fingerprint)
        stamp.write_text(want)
    return objects, todo, seal


def compile_all(units, flags, outdir: Path, label):
    """units: (src, tag) or (src, tag, extra_flags). Returns the object paths.

    The third element exists for the one thing that is per-source rather than
    per-set: a component's own -D. cap_keep gives a plugin a namespace out of
    its id, and the id arrives as CAP_KEEP_ID from the plugin's CMakeLists, so
    two plugins in one set compile with two different values of it and a
    single flags list cannot say that.
    """
    outdir.mkdir(parents=True, exist_ok=True)
    todo, objects, fingerprint = [], [], _fingerprints()
    for unit in units:
        src, tag = unit[0], unit[1]
        extra = list(unit[2]) if len(unit) > 2 else []
        obj = outdir / (tag + ".o")
        dep = outdir / (tag + ".d")
        objects.append(obj)
        if _stale(obj, src, dep, fingerprint, flags + extra):
            obj.with_suffix(".sum").unlink(missing_ok=True)
            todo.append((src, obj, dep, extra))
    if not todo:
        return objects, 0

    errors = []

    def one(job):
        src, obj, dep, extra = job
        # Compile to a private name and rename into place. Several processes
        # may build this same shared outdir at once - `wasmsim check` runs 35
        # `harness.py render` calls for one plugin id, which is one set of
        # object paths - and a half-written .o or .d that another process
        # reads is a wrong answer, not a failed one. os.replace is atomic on
        # POSIX, so a reader sees either the old file or the new one.
        stem = f".{os.getpid()}.{threading.get_ident():x}.tmp"
        otmp, dtmp = Path(str(obj) + stem), Path(str(dep) + stem)
        command = ([*LAUNCH, CC, "-c", str(src), "-o", str(otmp), "-MMD", "-MF", str(dtmp)]
               + flags + extra)
        r = subprocess.run(command, capture_output=True, text=True)   # namecheck: ok the name of the unchanged lines below, as in its wasmsim twin
        if r.returncode != 0:
            otmp.unlink(missing_ok=True)
            dtmp.unlink(missing_ok=True)
            errors.append((src, r.stderr.strip()))
            return
        # The .d first: _stale() treats a missing .d as stale, so publishing
        # the .o first would leave a window where the object looks current
        # and its dependency list is not there yet.
        if dtmp.exists():
            os.replace(dtmp, dep)
        os.replace(otmp, obj)
        _record(obj, src, dep, fingerprint, flags + extra)
        if r.stderr.strip():
            print(r.stderr.strip(), file=sys.stderr)

    with concurrent.futures.ThreadPoolExecutor(max_workers=JOBS) as pool:
        list(pool.map(one, todo))

    if errors:
        src, msg = errors[0]
        raise Refused(f"{label}: {src} did not compile\n{msg}"
                      + (f"\n  ({len(errors) - 1} more failed)" if len(errors) > 1 else ""))
    return objects, len(todo)


def link(objs, out: Path, extra=()):
    """Link, unless `out` was linked from these inputs and is newer than each.

    Two reasons, one of which is correctness. The relink used to be
    unconditional, so a tier-2 render paid it on every call even when nothing
    had changed; and because `wasmsim check` runs many `harness.py render`
    calls against the one path this writes, an unconditional in-place relink
    let one process rewrite the executable another was about to exec. The
    skip removes most of that window and the rename closes the rest: a
    process that already opened the old inode keeps running it, and one that
    opens the path afterwards gets a complete file either way.
    """
    ins = [Path(o) for o in objs] + [Path(e) for e in extra
                                     if not str(e).startswith("-")]
    # A dropped object makes no input newer: without the list, another branch's executable survives.
    record, inputs = Path(f"{out}.inputs"), "\n".join(map(str, [*objs, *extra]))
    if out.exists() and record.exists() and record.read_text() == inputs:
        stamp = out.stat().st_mtime
        if all(p.exists() and p.stat().st_mtime <= stamp for p in ins):
            return
    tmp = Path(str(out) + f".{os.getpid()}.{threading.get_ident():x}.tmp")
    cmd = [CC] + [str(o) for o in objs] + list(extra) + ["-o", str(tmp), "-lm"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        tmp.unlink(missing_ok=True)
        raise Refused(f"link failed for {out.name}\n{r.stderr.strip()}")
    os.replace(tmp, out)
    record.write_text(inputs)


# --------------------------------------------------------------------------
# LVGL, once
# --------------------------------------------------------------------------

def depth_suffix(depth):
    """The path fragment a reference build's own artefacts carry - `_32`,
    or nothing for the real depth-16 build. One spelling for build.py,
    wasmsim.py and this file's own build_lvgl(), so `_32` vs `-32` is never
    a question two of the three answer differently."""
    return f"_{depth}" if depth else ""


def _write_config(out, text):
    """Only when it changed, so make-style rebuilds see an untouched header untouched."""
    if not out.exists() or out.read_text() != text:
        BUILD.mkdir(parents=True, exist_ok=True)
        out.write_text(text)
    return out


# @req APP-28 The Android libraries' LVGL: 32 bits, with a pool that holds what the board's 96 KB holds at 16 bits (twice the bytes a pixel;
# the 2x one four times the pixels on top). The key is the `depth` build_lvgl() and lv_flags() take; the phone has the memory.
ANDROID_COLOUR = {"android": 2, "android-2x": 8}

# What a 24-bit and a 32-bit image's Kconfig turns on over the 16-bit config (panel/main/Kconfig.projbuild, panel/sdkconfig.depth32): `lvconf.py check` holds this to it.
FULL_COLOUR_SUPPORT = {24: ("CONFIG_LV_DRAW_SW_SUPPORT_RGB888",), 32: ("CONFIG_LV_DRAW_SW_SUPPORT_RGB888", "CONFIG_LV_DRAW_SW_SUPPORT_XRGB8888")}


@functools.lru_cache(maxsize=None)
def ref_lv_config(depth):
    """The real lv_target_config.h with only its colour-depth options
    changed, for a full-depth *reference* build (lumilang/render_harness,
    tools/wasmsim's docs module) - never a real target, which is
    LV_COLOR_DEPTH=16 always (panel/sdkconfig.defaults, panel/sdkconfig.qemu).

    Parsed with lvconf.py's own committed_pairs() rather than a second,
    hand-rolled reader of its output format - but not rendered with its
    render(), whose header text asserts a real target's sdkconfig as the
    source; a depth-32 file has no such source and saying so would be a
    provenance claim lvconf.py's own `check` could never verify. Cached per
    depth: build_lvgl() and lv_flags() each ask for this within the same
    build, and it is pure I/O plus a dict patch, not a compile.
    """
    pairs = lvconf.committed_pairs()
    if pairs is None:
        raise Refused("plugin/host/lv_target_config.h is missing.\n"
                      "  python3 plugin/host/lvconf.py generate")
    if depth == "2x":
        return _pooled_config(pairs, "2x", 4)
    if depth in ANDROID_COLOUR:
        return _pooled_config(_full_colour_pairs(pairs, 32), depth, ANDROID_COLOUR[depth])
    if depth == WITH_OBJECTS:
        return HOST / "lv_target_config.h"
    if depth == SCALE_REFERENCE:
        return _scale_reference_config(pairs)
    patched = _full_colour_pairs(pairs, depth)
    lines = [f"/* A synthetic LV_COLOR_DEPTH={depth} comparison config, derived",
            f" * from {HOST / 'lv_target_config.h'} - not lvconf.py's own",
            " * output and not checked by `lvconf.py check`. No real target",
            " * this project ships is ever anything but 16; see harness.py's",
            " * ref_lv_config(). */", "#pragma once", ""]
    lines += [f"#define {k} {v}" for k, v in patched]
    text = "\n".join(lines) + "\n"
    return _write_config(BUILD / f"lv_target_config_{depth}.h", text)


def _full_colour_pairs(pairs, depth):
    """`pairs` with LVGL's colour depth and draw format at `depth` (24 or 32), and the draw support that depth adds."""
    found_flag, found_depth, found_format = False, False, False
    patched = []
    for k, v in pairs:
        if k == "CONFIG_LV_COLOR_DEPTH_16":
            k, v, found_flag = f"CONFIG_LV_COLOR_DEPTH_{depth}", "1", True
        elif k == "CONFIG_LV_COLOR_DEPTH":
            v, found_depth = str(depth), True
        elif k == "CONFIG_LV_COLOR_FORMAT_RGB565":   # LVGL 9.6 draws in this, not LV_COLOR_DEPTH
            k, v, found_format = "CONFIG_LV_COLOR_FORMAT_" + {24: "RGB888", 32: "XRGB8888"}[depth], "1", True
        patched.append((k, v))
    if not (found_flag and found_depth and found_format):
        raise Refused("lv_target_config.h no longer has the 16-bit depth "
                      f"option(s) this needed to patch for depth={depth} - "
                      "it changed shape upstream; update ref_lv_config()")
    return list({**dict(patched), **dict.fromkeys(FULL_COLOUR_SUPPORT[depth], "1")}.items())   # an option the real config leaves out is added


HOST_POOL = HOST / "lv_host_pool.h"   # the pool a 64-bit host needs to admit what a board admits
# LVGL's failed asserts abort rather than spin forever, as panel/main/CMakeLists.txt makes them restart the panel.
LV_ASSERT_HOOK = ROOT / "panel" / "main" / "lvhook"
LV_ASSERT_FLAGS = [f"-I{LV_ASSERT_HOOK}", "-DLV_ASSERT_USE_CUSTOM_INCLUDE=1",
                   '-DLV_ASSERT_CUSTOM_INCLUDE="lv_assert_hook.h"']


def _pooled_config(pairs, name, pool_factor):
    """`pairs` with a pool `pool_factor` times the board's: --density 2's LVGL (a `depth` of "2x", 4x the pixels - a d=2 draw
    of a 1x-sized gradient bar outgrew the panel's 96 KB and LVGL skipped the fill, test_parity.py) and the Android libraries'.
    Its figures are never printed (host_render.c's MEASURED()), so the size claims nothing."""
    patched = [(key, str(int(value) * pool_factor) if key == "CONFIG_LV_MEM_SIZE" else value) for key, value in pairs]
    if dict(pairs).get("CONFIG_LV_MEM_SIZE") in (None, "0"):
        raise Refused("lv_target_config.h has no CONFIG_LV_MEM_SIZE to scale for a larger pool")
    text = "\n".join([f"/* lv_target_config.h with a {pool_factor}x LV_MEM pool, for the {name} build only;",
                      " * see harness.py's _pooled_config(). */", "#pragma once", ""]
                     + [f"#define {key} {value}" for key, value in patched]) + "\n"
    return _write_config(BUILD / f"lv_target_config_{name.replace('-', '_')}.h", text)


# lvglcmp's reference LVGL (UI-124, CAP-3): the real config with lv_scale, lv_line, lv_flex and the widget classes a hand-written
# screen uses (arc, bar, slider, button, label, and list, table and switch for the long lists) on, and LVGL patch 0015 over it, so the stock arm can draw what the firmware drew
# until the repeat-built scale replaced it and what LumiLang's widgets are compared with. Not a target's config.
SCALE_REFERENCE = "scale-reference"
SCALE_REFERENCE_PATCHES = (ROOT / "panel" / "test" / "lvglcmp" / "reference" / "0015-scale-tick-invariants.patch",)


def _scale_reference_config(pairs):
    """The real config with the widgets and layout a hand-written LVGL screen uses on."""
    names = ("CONFIG_LV_USE_SCALE", "CONFIG_LV_USE_LINE", "CONFIG_LV_USE_FLEX", "CONFIG_LV_USE_ARC", "CONFIG_LV_USE_BAR",
             "CONFIG_LV_USE_SLIDER", "CONFIG_LV_USE_BUTTON", "CONFIG_LV_USE_LABEL", "CONFIG_LV_USE_LIST", "CONFIG_LV_USE_TABLE",
             "CONFIG_LV_USE_SWITCH", "CONFIG_LV_USE_BUTTONMATRIX", "CONFIG_LV_USE_CHART",
             "CONFIG_LV_USE_OBSERVER")
    # LVGLCMP_POOL_FACTOR (versus/versus.py): 64-bit pointers fill the board's pool with rows a board still holds.
    factor = int(os.environ.get("LVGLCMP_POOL_FACTOR", "1"))
    patched = [(key, str(int(value) * factor) if key == "CONFIG_LV_MEM_SIZE" else value) for key, value in pairs if key not in names]
    patched = [(key, "3" if key == "CONFIG_LV_GRADIENT_MAX_STOPS" else value) for key, value in patched] + [(key, "1") for key in names]
    if os.environ.get("LVGLCMP_PRODUCT") == "1":   # versus/versus.py, for both sides
        patched = [(key, "0" if re.match(r"CONFIG_LV_(USE_ASSERT|WIDGETS_HAS_DEFAULT_VALUE)", key) else value) for key, value in patched]
    text = "\n".join(["/* lv_target_config.h with lv_scale, lv_line, lv_flex and the widget classes on, for lvglcmp's reference arm only;",
                      " * see harness.py's SCALE_REFERENCE. */", "#pragma once", ""]
                     + [f"#define {key} {value}" for key, value in patched]) + "\n"
    return _write_config(BUILD / "lv_target_config_scale_reference.h", text)


# @req MEA-8. The pixel meter (lumilang_debug.h) in LVGL's blend (patches/lvgl/0020) and the engine: every host build counts,
# no board image does. LUMILANG_PIXEL_METER=0 in the environment builds the host without it, as a board's image is.
PIXEL_METER_FLAGS = [] if os.environ.get("LUMILANG_PIXEL_METER") == "0" else ["-DLUMILANG_PIXEL_METER=1"]
# The LVGL guards panel/main/CMakeLists.txt sets (LUMILANG_LV_GUARDS there), here too, with the trap that fails a run reaching one.
LV_GUARDS = ["SHADOW", "BLUR", "TRIANGLE", "TILED_IMAGE", "FS", "CACHE_STORE", "LINE", "OBJECTS", "GRADIENT", "ARC", "UNREAD"]
# @req UI-180. The capability flags (PANEL_LVGL_<FLAG>, panel/main/CMakeLists.txt's FLAG:GUARD pairs) a build turns off: PANEL_LVGL_PROFILE=<name>
# reads panel/sdkconfig.lvgl-<name> as plugc does, PANEL_LVGL_<FLAG>=0 turns one off; the default keeps the code, as every shipped image does.
LV_CAPABILITIES = dict(pair.split(":") for pair in re.search(r"set\(PANEL_LVGL_CAPABILITIES ([^)]+)\)", (ROOT / "panel" / "main" / "CMakeLists.txt").read_text()).group(1).split())


def lv_flags_off(environment):
    """The capability flags the environment turns off, by name, a profile no fragment names refused."""
    profile = environment.get("PANEL_LVGL_PROFILE") or "default"
    fragment = ROOT / "panel" / f"sdkconfig.lvgl-{profile}"
    if profile != "default" and not fragment.is_file():
        raise Refused(f"PANEL_LVGL_PROFILE={profile}: no {rel(fragment)}")
    off = set(re.findall(r"^CONFIG_PANEL_LVGL_(\w+)=n$", fragment.read_text(), re.M)) if profile != "default" else set()
    return sorted(off | {flag for flag in LV_CAPABILITIES if environment.get(f"PANEL_LVGL_{flag}") == "0"})


LV_FLAGS_OFF = lv_flags_off(os.environ)
LV_GUARDS += [LV_CAPABILITIES[flag] for flag in LV_FLAGS_OFF]
# HW-193: SWAP_RGB565's cut is LVGL's own switch (Kconfig.projbuild sets it on a board), not a patch guard.
LV_SWAP_OFF = ["-DLV_DRAW_SW_SUPPORT_RGB565_SWAPPED=0"] if "SWAP_RGB565" in LV_FLAGS_OFF else []
# @req CAP-8. LVGL's object system, not compiled with the OBJECTS guard (panel/main/CMakeLists.txt's pattern): a call into it fails the link.
LV_OBJECT_SOURCES = re.compile(re.search(r'set\(LV_OBJECT_SOURCES "([^"]+)"\)', (ROOT / "panel" / "main" / "CMakeLists.txt").read_text()).group(1))
# The real config with LVGL's objects compiled, for the tests that drive LVGL itself through them; SCALE_REFERENCE keeps them too.
WITH_OBJECTS = "objects"
LV_GUARD_FLAGS = [] if os.environ.get("LUMILANG_LV_GUARDS") == "0" else [f"-DLUMILANG_LV_NO_{guard}=1" for guard in LV_GUARDS] + ["-DLUMILANG_LV_GUARD_TRAP=1"]
# LVGL's side of the meter: a patch over the firmware's, applied only with the flag, so a board's LVGL files and their paths are untouched.
PIXEL_METER_PATCHES = (HOST / "patches" / "lvgl" / "0020-pixel-meter.patch",) if PIXEL_METER_FLAGS else ()


def _kept_by(depth):
    """The guards a build of LVGL leaves off: its objects and the arms LumiLang never asks for, for the tests of LVGL and lvglcmp's stock
    arm, which also draws its arcs, lines and gradients."""
    kept = {"-DLUMILANG_LV_NO_OBJECTS=1", "-DLUMILANG_LV_NO_ARC=1", "-DLUMILANG_LV_NO_UNREAD=1"} if depth in (SCALE_REFERENCE, WITH_OBJECTS) else set()
    if depth in ANDROID_COLOUR:
        kept.add("-DLUMILANG_LV_NO_GRADIENT=1")   # @req APP-28 the phone draws a ramp with LVGL's gradient in 8 bits (lumilang_paint.inc)
    return kept | ({"-DLUMILANG_LV_NO_LINE=1", "-DLUMILANG_LV_NO_GRADIENT=1"} if depth == SCALE_REFERENCE else set())


def lv_flags(depth=None):
    conf = HOST / "lv_target_config.h" if not depth else ref_lv_config(depth)
    return [f"-I{LVGL}", f"-I{LVGL / 'src'}", f"-I{LVGL.parent}",
            f"-include{conf}", f"-include{HOST_POOL}", *LV_ASSERT_FLAGS, *PIXEL_METER_FLAGS,
            *(guard for guard in LV_GUARD_FLAGS if guard not in _kept_by(depth)),
            "-DCONFIG_LV_DRAW_SW_SUPPORT_I1=1", *LV_SWAP_OFF,   # the host's --color i1 preview; no target draws I1
            *(["-DLUMILANG_FULL_COLOUR=1", "-DLUMILANG_EXACT_MOTION=1"] if depth in ANDROID_COLOUR else [])]


def _lvgl_is_current(library, root):
    """True when `library`'s mtime already covers every LVGL source under `root`, a
    checkout no job back-dates - see build_lvgl() for why this one pass beats
    stat-ing all 459 dependency files. The tracked config and hook are judged
    by their bytes, in lvgl_relink()'s record."""
    if not library.exists():
        return False
    stamp = library.stat().st_mtime
    newest = 0.0
    for f in root.rglob("*.[ch]"):
        m = f.stat().st_mtime
        if m > newest:
            newest = m
            if newest > stamp:
                return False
    return newest <= stamp


def lvgl_units(root, depth=None):
    """lvglpatch.units() and the assert report LV_ASSERT_HANDLER calls, a patch that no longer applies refused."""
    also = (SCALE_REFERENCE_PATCHES if depth == SCALE_REFERENCE else ()) + PIXEL_METER_PATCHES
    try:
        units = lvglpatch.units(root, also) + [(LV_ASSERT_HOOK / "lv_assert_hook.c", "panel_assert_hook", [])]
    except lvglpatch.PatchError as e:
        raise Refused(f"{e}\n  panel/main/patches/lvgl/ is written against the "
                      "LVGL panel/main/idf_component.yml pins") from None
    objects = "-DLUMILANG_LV_NO_OBJECTS=1" not in lv_flags(depth)
    return [unit for unit in units if objects or not LV_OBJECT_SOURCES.search(str(unit[0]))]


def lvgl_relink(library, units, built=0, inputs=(), flags=()):
    """Whether `library` needs linking: objects `built`, or last linked from other
    sources than `units`' - a patch added, dropped or edited changes those
    paths, not any object's mtime - or from other bytes of `inputs`.
    record_lvgl_link() after linking."""
    record, text = _lvgl_link_record(library, units, inputs, flags)
    return built or not library.exists() or not record.exists() or record.read_text() != text


def record_lvgl_link(library, units, inputs=(), flags=()):
    record, text = _lvgl_link_record(library, units, inputs, flags)
    record.write_text(text)


def _lvgl_link_record(library, units, inputs, flags=()):
    fingerprint = _fingerprints()
    return Path(f"{library}.srcs"), "\n".join([str(unit[0]) for unit in units] + [f"{path} {fingerprint(path)}" for path in inputs]
                                               + [str(flag) for flag in flags])


def build_lvgl(quiet=False, depth=None):
    """Compile LVGL for this machine into one archive.

    Every .c under src/, which is what the ESP-IDF component does
    (env_support/cmake/esp.cmake globs exactly this), with
    panel/main/patches/lvgl/ applied as the board build applies it. Files
    belonging to features the configuration turns off compile to nothing, so
    the set of sources is not a place the host and the target can differ.

    `depth`, when given, builds the full-colour-depth reference library
    instead (see ref_lv_config()) into its own archive and object
    directory - never the same path as the real depth-16 build, so a stale
    object never gets served across the two.
    """
    if not (HOST / "lv_target_config.h").exists():
        raise Refused("plugin/host/lv_target_config.h is missing.\n"
                      "  python3 plugin/host/lvconf.py generate")
    root = LVGL_DEP.require()
    srcs = sorted(root.glob("src/**/*.c"))
    if not srcs:
        # Not LVGL_DEP.report(): that text opens "LVGL is not on this
        # machine", and something plainly is. A directory that resolved and
        # holds no sources is its own fault to describe.
        raise Refused(f"{root} is there but holds no src/**/*.c, so it is not "
                      f"an LVGL checkout. Point $LVGL_DIR at one, or refill "
                      f"panel/managed_components/ with:\n"
                      f"  cd panel && . $IDF_PATH/export.sh && idf.py reconfigure")

    # The fast path, and it is most of what this function does.
    #
    # Checking 459 objects properly means reading 459 dependency files and
    # stat-ing every header in each - about forty thousand stats to conclude
    # that a library which has not changed since the first run has not
    # changed. Measured: 1.9 s of the 2.3 s a render took, against 0.08 s to
    # link and 8 ms to draw. So: one pass over LVGL's own sources and headers,
    # and if none is newer than the library, there is nothing to check. A
    # tinylab mounts LVGL read-only, where that is not merely a shortcut but
    # the truth.
    suffix = depth_suffix(depth) + "".join(f"_off-{flag.lower()}" for flag in LV_FLAGS_OFF)   # a cut build never reuses the default's objects
    lib = BUILD / f"liblvgl_host{suffix}.so"
    # The derived header for a depth build, not the real one: its bytes carry
    # ref_lv_config()'s own patching, which the real file's do not.
    conf = HOST / "lv_target_config.h" if not depth else ref_lv_config(depth)
    units = lvgl_units(root, depth)
    inputs = [conf, HOST_POOL, LV_ASSERT_HOOK / "lv_assert_hook.c", *sorted(LV_ASSERT_HOOK.glob("*.h"))]   # LVGL includes lvhook headers (color_fill_rgb565.h)
    # -fPIC because the result is a shared object. That is not a packaging
    # preference: linking an executable against 459 members of a static
    # archive was 1.8 s of the 2.3 s a render took, every time, for a library
    # that had not changed since the first run. Against one .so the linker has
    # one file to look at and the cost is gone.
    flags = [OPT, "-std=gnu17", "-w", "-fPIC"] + lv_flags(depth)
    if not lvgl_relink(lib, units, inputs=inputs, flags=flags) and _lvgl_is_current(lib, root):
        if not quiet:
            print(f"lvgl: {rel(lib)} is current")
        return lib
    t0 = time.time()
    objs, built = compile_all(units, flags, BUILD / f"lvgl{suffix}", "lvgl")
    if lvgl_relink(lib, units, built, inputs, flags):
        # Same rename-into-place as link(): every tier-2 executable carries an
        # -rpath to this .so, so a concurrent render is liable to be loading it
        # at the moment another process would otherwise truncate it.
        tmp = Path(str(lib) + f".{os.getpid()}.{threading.get_ident():x}.tmp")
        r = subprocess.run([CC, "-shared", "-o", str(tmp)]
                           + [str(o) for o in objs] + ["-lm"],
                           capture_output=True, text=True)
        if r.returncode != 0:
            tmp.unlink(missing_ok=True)
            raise Refused("could not link host LVGL:\n" + r.stderr.strip())
        os.replace(tmp, lib)
        record_lvgl_link(lib, units, inputs, flags)
    if not quiet:
        print(f"lvgl: {len(objs)} objects, {built} compiled, "
              f"{time.time() - t0:.1f}s -> {rel(lib)}")
    return lib


# --------------------------------------------------------------------------
# composing a set for the host
# --------------------------------------------------------------------------

SRCS_RE = re.compile(r"SRCS\s+((?:\"[^\"]+\"\s*)+)")
INC_RE = re.compile(r"INCLUDE_DIRS\s+((?:\"[^\"]+\"\s*)+)")
EMBED_RE = re.compile(r"EMBED_(?:TXT)?FILES\s+((?:\"[^\"]+\"\s*)+)")
DEFS_RE = re.compile(r"target_compile_definitions\s*\(([^)]*)\)")
DEF_RE = re.compile(r'([A-Za-z_][A-Za-z0-9_]*)="([^"]*)"')


def cmake_field(text, rx):
    m = rx.search(text)
    return re.findall(r'"([^"]+)"', m.group(1)) if m else []


# A component's idf_component.yml names a managed dependency the host cannot
# build (esp-mqtt needs a real broker socket and a real event loop task), so
# it gets a double instead of the real source.
#
# Until 2026-09-03 there was no entry here at all: a plugin declaring
# `espressif/mqtt` composed on the device and refused to compose on the
# host tier, silently - the one plugin behind two real incidents that night
# (DEV-13's retry loop, DEV-12's HEALTH publish) had zero coverage at the
# tier everyone reaches for first (PLAB-20).
MANAGED_ON_HOST = {"espressif/mqtt": lambda: [HOST / "fakes" / "fake_esp_mqtt.c"]}

# mqtt-link's broker/id/password are build-time environment substitutions -
# see its CMakeLists.txt's `foreach(var MQTT_LINK_URI ...)` loop, which sets
# them only `if(DEFINED ENV{...})`. component_parts()'s DEFS_RE below reads
# CMakeLists.txt as text, so it can see a literal `NAME="value"` and cannot
# see a variable substituted through `${var}="$ENV{${var}}"` - there is no
# literal name in the file to find. The real build gets a URI from whoever
# is doing a hand build, and never a default: DEV-13's CMakeLists.txt
# comment and the top-level CLAUDE.md rule both say a credential may not
# acquire one anywhere in this tree.
#
# The host tier has no such build and no board to dial, so without this its
# own init() would refuse before wait_for_link()'s retry loop - the thing
# DEV-13 exists to test - ever ran. This placeholder is Python, read only by
# this harness; it is never written into a CMakeLists.txt and never reaches
# a real image. It answers a different question than the CMake rule guards
# against ("does a shipped image carry a default broker" - no) rather than
# contradicting it.
HOST_ONLY_DEFS = {
    "mqtt-link": ['-DMQTT_LINK_URI="mqtt://host-test.invalid:1883"',
                  '-DMQTT_LINK_ID="host-test"'],
}

# A component's sources the host cannot build, added beside its CMakeLists.txt's SRCS (target_sources() there): their
# double instead. mqtt-link's LAN browse opens a real socket and its MAC needs the PSA library (test_lan_join.py runs
# both for real: the browse against a loopback responder, the MAC against the shared vectors).
HOST_ONLY_SOURCES = {"mqtt-link": [HOST / "fakes" / "fake_join.c"]}


# `broker=False` (a scenario image's `broker: none`) leaves HOST_ONLY_DEFS out: no server, as on a release image (PROV-2).
def component_parts(d: Path, broker=True):
    """A component's sources, include dirs and embedded files, from the one
    place that already declares them: its CMakeLists.txt. Re-listing them for
    the host would be a second manifest, and the two would disagree."""
    try:
        text = fetchdep.expand_pins((d / "CMakeLists.txt").read_text(), d)
    except fetchdep.FetchError as e:
        raise Refused(f"{d.name}: {e}") from None
    defs = []
    for block in DEFS_RE.findall(text):
        defs += [f'-D{k}="{v}"' for k, v in DEF_RE.findall(block)]
    defs += HOST_ONLY_DEFS.get(d.name, []) if broker else []
    extra = []
    manifest = d / "idf_component.yml"
    manifest_text = manifest.read_text() if manifest.exists() else ""
    for name, make in MANAGED_ON_HOST.items():
        if name in manifest_text:
            extra += make()
    extra += HOST_ONLY_SOURCES.get(d.name, [])
    return (
        [d / s for s in cmake_field(text, SRCS_RE)] + extra,
        [d / i for i in cmake_field(text, INC_RE)],
        [d / e for e in cmake_field(text, EMBED_RE)] + packed_documents(d, text),
        defs,
    )


def packed_documents(d: Path, text):
    """The bundles of a component's plug_documents() calls, whichever chip each is for."""
    out = BUILD / "packed" / d.name
    out.mkdir(parents=True, exist_ok=True)
    made = []
    for name in packdocument.named(text):
        bundle, data = out / name, packdocument.packed(d / name)
        if not bundle.exists() or bundle.read_bytes() != data:
            bundle.write_bytes(data)
        made.append(bundle)
    return made


def embed_stub(files, out: Path):
    """The symbols IDF's EMBED_TXTFILES would have produced.

    A plugin ships its LumiLang document as an embedded file and reaches it
    through `asm("_binary_x_lumi_json_start")`. On the host the assembler's
    .incbin puts the same bytes behind the same symbol, so the plugin source
    needs no #ifdef - it is the same line of C on both sides.
    """
    # .incbin is a dependency -MMD does not list: each file's fingerprint in the stub's text recompiles it on an edit.
    fingerprint = _fingerprints()
    lines = ['/* Generated by plugin/host/harness.py. */', *(f"/* {document.name} {fingerprint(str(document))} */" for document in files), '__asm__(']
    for f in files:
        sym = "_binary_" + re.sub(r"[^A-Za-z0-9]", "_", f.name)
        lines += [
            '    ".section .rodata\\n"',
            '    ".balign 4\\n"',
            f'    ".global {sym}_start\\n"',
            f'    "{sym}_start:\\n"',
            f'    ".incbin \\"{f}\\"\\n"',
            *([] if f.is_relative_to(BUILD / "packed") else ['    ".byte 0\\n"']),   # EMBED_TXTFILES terminates, plug_documents() does not
            f'    ".global {sym}_end\\n"',
            f'    "{sym}_end:\\n"',
        ]
    lines += ['    ".text\\n"', ');', '']
    text = "\n".join(lines)
    if not out.exists() or out.read_text() != text:
        out.write_text(text)
    return out


REAL = HOST / "real"


def https_note(choice):
    """One line, printed by every command that has a cap_https in it."""
    if choice == "real":
        return ("cap_https: REAL - plugin/host/real/real_cap_https.c over "
                "libcurl; requests reach a real server")
    return ("cap_https: fake - plugin/host/fakes/fake_cap_https.c; "
            "no request leaves this machine")


def real_https_parts():
    """libcurl, not a mount to check for. Unlike WAMR (a large archive built
    once per node) libcurl is a system library everywhere this harness runs,
    so there is nothing here to pre-flight: a machine without curl/curl.h
    fails compile_all's own Refused, with the compiler's own "No such file
    or directory", which says what is missing at least as plainly as a
    hand-written check would."""
    return [REAL / "real_cap_https.c"], [], ["-lcurl"]


# --------------------------------------------------------------------------
# which cap_tcp / cap_wol
# --------------------------------------------------------------------------
# @req PLG-55
#
# The choice is explicit: fake_cap_tcp.c and
# fake_cap_wol.c are scripted models a test can drive without a real socket or
# a real broadcast domain, and neither can answer "does this actually open a
# connection" - which is what plugin/host/real/real_cap_tcp.c is for. cap_wol
# rides along rather than getting its own flag because plugin/caps/cap_wol/
# cap_wol.c is already pure POSIX plus cap_tcp_up() (@req PLG-19's own header
# says so) - real cap_tcp is the only thing standing between it and running
# unchanged here, so `--net=real` hands it the real capability it was always
# written to sit on top of, not a second implementation.
#
# Default `fake`: no existing suite changes meaning by this option appearing.

def net_note(choice):
    """One line, printed by every command that has cap_tcp in it."""
    if choice == "real":
        return ("cap_tcp: REAL - plugin/host/real/real_cap_tcp.c; a real "
                 "socket is opened. cap_wol (if composed): REAL - "
                 "plugin/caps/cap_wol/cap_wol.c, unchanged")
    return ("cap_tcp: fake - plugin/host/fakes/fake_cap_tcp.c; no socket "
            "is opened")


def real_caps_note(https, net, keep):
    """cmd_test's per-suite line ends with which capabilities this run's
    --https/--net/--keep opted into for real, if any; kept out of cmd_test for its complexity gate."""
    bits = []
    if https == "real":
        bits.append("cap_https REAL")
    if net == "real":
        bits.append("cap_tcp/cap_wol REAL")
    if keep == "real":
        bits.append("cap_keep REAL")
    return "".join(f", {b}" for b in bits)


# --------------------------------------------------------------------------
# which cap_keep
# --------------------------------------------------------------------------
# @req PLG-56
#
# fake_cap_keep.c is in-memory and starts empty on every process, the right
# double for a plugin's own call sequence and unable to answer the one thing
# `keep` exists for: a pairing token surviving a reboot. real_cap_keep.c
# writes a real file per key under a sandboxed directory ($CAP_KEEP_DIR, or
# a fresh mkdtemp(3) sandbox if unset) instead. Same shape as --net,
# same default.

def keep_note(choice):
    """One line, printed by every command that has cap_keep in it."""
    if choice == "real":
        return ("cap_keep: REAL - plugin/host/real/real_cap_keep.c; a real "
                 "file is written, under $CAP_KEEP_DIR or a fresh sandbox")
    return ("cap_keep: fake - plugin/host/fakes/fake_cap_keep.c; nothing "
            "survives this process")


def print_backend_notes(https, net, keep):
    """cmd_test's opening lines, one per --https/--net/--keep choice; kept out of cmd_test for its length gate."""
    print(https_note(https))
    print(net_note(net))
    print(keep_note(keep))


USES_REAL = re.compile(r"@double-uses-real\s+(\S+)")


def fake_for(component):
    """The sources that stand in for one capability.

    Usually one file. Sometimes two: a double may declare that it delegates to
    the real capability rather than modelling it -

        @double-uses-real plugin/caps/cap_control/cap_control.c

    - in which case the real implementation is compiled into the harness
    unchanged and the double supplies only the leaf it delegates to. That is
    available exactly when a capability is pure logic with the platform
    underneath it, and where it is available it is not a fidelity risk at all,
    because there is nothing to keep in step.
    """
    f = HOST / "fakes" / f"fake_{component}.c"
    if not f.exists():
        raise Refused(
            f"no host double for capability component '{component}'.\n"
            f"  A plugin in this set reaches a capability the harness cannot\n"
            f"  stand in for. Write {f.relative_to(ROOT)}, implementing exactly\n"
            f"  the `exposes` list in {component}/capability.json —\n"
            f"  plugin/test/test_boundaries.py checks that it does.")
    out = [f]
    for rel in USES_REAL.findall(f.read_text()):
        real = ROOT / rel
        if not real.exists():
            raise Refused(f"{f.relative_to(ROOT)} says it uses {rel}, "
                          f"which is not in this tree.")
        out.append(real)
    if component == "cap_reading":
        out.append(READING / "reading.c")   # the panel's list, not a surface the capability exposes
    return out


def python_real_parts(without_renderer=False):
    """The python capability as the firmware compiles it (PLG-102): cap_python.c, python_vm.c and MicroPython's
    embed package, which genembed.py makes once per pin. (srcs, incs, link, per_src). `without_renderer`: LumiLang's
    number functions come from python_number_host.c, not lumilang.c (PLG-176). @req PLG-103"""
    cap = CAPS / "cap_python"
    made = subprocess.run([sys.executable, str(cap / "genembed.py")], capture_output=True, text=True)
    if made.returncode:
        raise Refused(f"no MicroPython embed package: {made.stderr.strip()}")
    package = Path(made.stdout.strip())
    third_party = sorted((package / "py").glob("*.c")) + [package / "shared/runtime/gchelper_generic.c",
                                                          package / "port/mphalport.c"]
    ours = [cap / "cap_python.c", cap / "python_vm.c", cap / "python_json.c", cap / "python_math.c"]
    number = NUMBER_HOST if without_renderer else []
    mark = f"-fmacro-prefix-map={package}/py/=micropython-py-"   # with the wrap, a failed check stops the script (PLG-136)
    stream = [JSON_STREAM / "json_stream.c"] + ([lwjson_source()] if without_renderer else [])   # a renderer build links LwJSON beside luminode.c
    return (ours + number + stream + third_party,
            [cap / "port", package, cap, cap / "include", JSON_STREAM / "include", lwjson_dir(), *([ROOT / "lumilang" / "engine", LUMILANG_INCLUDE] if without_renderer else [])],
            ["-lm", "-Wl,--wrap=mp_compile", "-Wl,--wrap=mp_seq_multiply", "-Wl,--wrap=mp_cstack_check", "-Wl,--wrap=mp_obj_equal", "-Wl,--wrap=mp_unary_op,--wrap=mp_call_function_n_kw,--wrap=mp_call_method_n_kw,--wrap=m_malloc_maybe", "-Wl,--wrap=__assert_fail"],
            {**{src: [mark] for src in ours}, **{src: ["-w", mark] for src in third_party}})


def real_component_parts(cname, d, https, net, keep, python="fake"):
    """Which components compose() puts in for real instead of faking, for
    --https/--net/--keep: (extra srcs, extra incs, extra link,
    per_src updates), or None if `cname` isn't one of these or its toggle
    is still 'fake'. Out of compose()'s own per-component loop on purpose -
    a fifth toggle costs one branch here, not one in a function the
    complexity gate already watches."""
    if cname == "cap_https" and https == "real":
        s, i, l = real_https_parts()
        return s, i, l, {}
    if cname == "cap_tcp" and net == "real":
        # tcp_posix.c is cap_tcp_resolve()/_connect()/_probe()/_close() -
        # the part of the device file with nothing device-specific in it,
        # one copy shared with cap_tcp.c rather than a second one drifting
        # here. real_cap_tcp.c is only cap_tcp_up(). See its own header.
        return [REAL / "real_cap_tcp.c", CAPS / "cap_tcp" / "tcp_posix.c"], [], [], {}
    if cname == "cap_wol" and net == "real":
        # Unchanged: cap_wol.c is already pure POSIX plus cap_tcp_up() -
        # see net_note()'s header comment above. component_parts(d) reads
        # its sources from cap_wol's own CMakeLists.txt (cap_wol.c and
        # wol_frame.c, its own translation unit) rather than re-listing
        # them here as a second, driftable manifest.
        s, i, e, defs = component_parts(d)
        return s, i, [], {src: defs for src in s}
    if cname == "cap_keep" and keep == "real":
        return [REAL / "real_cap_keep.c"], [], [], {}
    if cname == "cap_python" and python == "real":
        return python_real_parts()
    return None


def compose(ids, name, https="fake", net="fake", keep="fake", python="fake", broker=True):
    """Resolve the set with plugc, and lay out what the host has to compile.

    The resolver is the firmware's resolver. If a set would be refused for the
    device - an unsatisfiable capability, two plugins demanding incompatible
    versions of one - it is refused here too, before a single file compiles,
    with the same message.
    """
    res = plugc.resolve(ids)
    setdir = BUILD / "sets" / name
    (setdir / "components").mkdir(parents=True, exist_ok=True)
    comp = plugc.generate(res, setdir, plugc.DEFAULT_TARGET)

    # The core's reader comes too: tier 1 parses what it keeps as text,
    # so a document refused on the device is refused here, on the same piece.
    srcs = [comp / "plugin_set.c", PLUG / "plug.c",
            HOST / "core" / "host_plug.c", HOST / "core" / "host_shim.c",
            HOST / "core" / "host_tasks.c", HOST / "core" / "host_console.c",
            HOST / "fakes" / "fake_reset.c", ENGINE / "luminode.c", ENGINE / "luminode_merge.c", PORT_HOST_SRC,
            JSON_STREAM / "json_stream.c", JSON_STREAM / "json_pick.c", lwjson_source(), HEX_TEXT / "hex_text.c",
            IMAGE_DECODE / "image_decode.c", IMAGE_DECODE / "image_decode_codec.c",
            PANEL_MAIN / "plug_doc.c", ENGINE / "lumibundle.c", PORT_HOST / "lumibundle_host.c",
            ENGINE / "generated" / "lumilang_words.c",
            ENGINE / "generated" / "lumilang_value.c"]
    incs = [HOST / "shim", HOST / "core", HOST / "fakes", HOST / "render",
            PLUG / "include", JSON_STREAM / "include", HEX_TEXT / "include", IMAGE_DECODE / "include", IMAGE_DECODE, READING / "include", CJSON, PANEL_MAIN, *ENGINE_INCS, lwjson_dir()]
    fakes = []
    link = []
    # A component's own -D, which only its own sources get. See compile_all.
    per_src = {HOST / "core" / "host_plug.c": [f'-DHOST_SCREENS_DIR="{PANEL_MAIN / "screens"}"']}   # plug_builtin()'s files

    for cname, rec in sorted(res["components"].items()):
        d = Path(rec["dir"])
        if d.parent == CAPS:
            real = real_component_parts(cname, d, https, net, keep, python)
            if real:
                s, i, l, defs = real
                srcs += s
                incs += i
                link += l
                per_src.update(defs)
                incs.append(d / "include")
                continue
            fakes.append(cname)
            srcs += fake_for(cname)
            incs.append(d / "include")
            continue
        s, i, e, defs = component_parts(d, broker)
        srcs += s
        incs += i
        for src in s:
            per_src[src] = defs
        if e:
            gen = setdir / f"{cname}_embed.c"
            srcs.append(embed_stub(e, gen))
        # A library plugin publishing a capability: its header is what the
        # consumer includes, and it lives in the plugin's own include dir,
        # which component_parts already picked up.

    return res, setdir, srcs, [p for p in incs if p.exists()], fakes, per_src, link


def fake_flags(include_directories):
    """fakes.h's websocket half, for a set whose include path has cap_ws.h: a -D, never a __has_include (CI-56)."""
    has_websocket = any((Path(directory) / "cap_ws.h").is_file() for directory in include_directories)
    return ["-DFAKES_HAVE_WS=1"] if has_websocket else []


def base_flags(incs):
    # -pthread everywhere: the task shim gives each plugin task a real thread,
    # handed a baton one at a time. See plugin/host/shim/freertos/FreeRTOS.h.
    return ([OPT, "-std=gnu17", "-g", "-pthread", "-DLUMILANG_TEST_HOOKS=1"] + WARN
            + fake_flags(incs) + [f"-I{directory}" for directory in incs])


# --------------------------------------------------------------------------
# tier 1
# --------------------------------------------------------------------------

# A test's own build flags for every unit it links, after the component's own: `/* host-def: -DX=1 */` or `-UX`.
TEST_FLAGS_PATTERN = re.compile(r"^/\* host-def: (-[DU]\S+) \*/$", re.M)


def test_build(name, t):
    """A test's own defines, and its build directory."""
    test_flags = TEST_FLAGS_PATTERN.findall(t.read_text())
    # Staleness is by mtime, not flags: a define change needs its own directory.
    return test_flags, BUILD / "t1" / name / (t.stem + "".join(test_flags).replace("=", "_"))


def host_tests(pid):
    return sorted((PLUGINS / pid).glob("test_*.c"))


def cmd_test(a):
    ids = a.plugins or [p.name for p in sorted(PLUGINS.iterdir())
                        if (p / "plugin.json").exists() and host_tests(p.name)]
    if not ids:
        print("no plugin in this tree carries a host test yet (PLG-20).")
        return 1

    extra_ids = list(getattr(a, "with_", None) or [])
    if extra_ids and len(ids) != 1:
        raise Refused("--with composes one set, so it goes with exactly one "
                      "plugin: `harness.py test <plugin> --with <other>`.")

    rc, ran, skips = 0, 0, []
    print_backend_notes(a.https, a.net, a.keep)
    for pid in ids:
        tests = host_tests(pid)
        if not tests:
            print(f"{pid}: no test_*.c in {(PLUGINS / pid).relative_to(ROOT)} "
                  f"— PLG-20 asks for one")
            rc = 1
            continue
        t0 = time.time()
        # The set a tier-1 suite runs against is normally the plugin on its
        # own, which is the cheapest thing that can be true. Some properties
        # are not about one plugin though - PLG-31's "a job whose plugin has
        # been stopped never delivers its result" needs a second app to hand
        # the screen to, because stop() is what handing it over calls - and
        # for those the set is composed the way `render --with` composes one.
        set_ids = [pid] + extra_ids
        name = f"t1-{'-'.join(set_ids)}-{a.https}-{a.net}-{a.keep}-{SANITIZE_TAG}"
        res, setdir, srcs, incs, fakes, per_src, extra = compose(
            set_ids, name, https=a.https, net=a.net, keep=a.keep)
        # Two plugins in one set may both REQUIRE json, and the same file twice
        # is a link error. cmd_render has said this since the day samsung-tv
        # and plugin-manager could first be drawn together; a tier-1 set can
        # hold two plugins now, so it says it here too.
        srcs = list(dict.fromkeys(srcs))
        for t in tests:
            test_flags, test_directory = test_build(name, t)
            units = [(s, f"{pid}__{s.stem}", per_src.get(s, []) + test_flags)
                     for s in srcs + [t]]
            objects, built = compile_all(units, base_flags(incs) + SANITIZE, test_directory, pid)
            executable = test_directory / "run"
            link(objects, executable, extra=["-pthread"] + extra + SANITIZE)
            build_s = time.time() - t0
            t1 = time.time()
            env = dict(os.environ, FIXTURES=str(FIXTURES), **SANITIZE_ENV)
            finished = subprocess.run([str(executable)], capture_output=True, text=True, errors="replace", env=env)   # a failure may print any byte
            run_s = time.time() - t1
            relay_suite(finished.stdout, f"{pid}/{t.name}", skips)
            if finished.returncode != 0:
                sys.stderr.write(finished.stderr)
                rc = 1
            print(f"  {pid}/{t.name}: build {build_s:.2f}s "
                  f"({built} compiled), run {run_s * 1000:.0f}ms, "
                  + (f"set {'+'.join(set_ids)}, " if extra_ids else "")
                  + f"caps faked: {', '.join(fakes) or 'none'}"
                  + real_caps_note(a.https, a.net, a.keep))
            ran += 1
            t0 = time.time()
    print_closing(ran, skips)
    return rc


def relay_suite(stdout, label, skips):
    for line in stdout.splitlines():
        if line.startswith("@@"):
            continue                      # runtime chatter, not results
        if line.startswith("  SKIP  "):
            skips.append(f"{label}: {line[8:]}")
        print(line)


# @req LAB-18
# A skip is not a pass (#490, CI-14): the closing line counts and names every one.
def print_closing(ran, skips):
    print(f"\ntier 1: {ran} suite(s)"
          + (f", {len(skips)} test(s) SKIPPED, not passed:" if skips else ""))
    for s in skips:
        print(f"  SKIP  {s}")


# --------------------------------------------------------------------------
# tier 2
# --------------------------------------------------------------------------


# What the panel's own screens claim about themselves, in the shape a plugin
# manifest has, so uicheck's app rules can be run over them unchanged.
OS_MANIFEST = {
    "id": "os",
    "name": "the panel's own screens",
    "kind": "app",
    "designed_for": {"shape": "any", "min": [240, 240]},
}


def write_dumps(pid, stdout, prefix, manifest=None, doc=None):
    """The stream, as the documents lumilang/uicheck.py reads.

    lumilang/TREEDUMP.md defines one format with two serialisations: a JSON
    document with a `panel` object, and the console stream the emulator
    prints, which has nowhere to put the panel and so has to be told it. The
    host producer has both halves in hand, so it writes the document - which
    is what makes a dump a complete case that a consumer can grade on its own
    with no emulator anywhere near it.

    `manifest` goes in too. Two of TOUCH.md's rules are about the plugin
    rather than the pixels - what shape it was drawn for, whether it is the
    home app - and they are answerable only if the plugin's own claims travel
    with the screen.
    """
    if manifest is None:
        manifest = json.loads((PLUGINS / pid / "plugin.json").read_text())
        manifest.pop("provenance", None)
    written = []
    for d in dump_documents(stdout, manifest, doc or pid):
        out = Path(f"{prefix}-{d['panel']['w']}x{d['panel']['h']}.json")
        out.write_text(json.dumps(d, indent=2) + "\n")
        written.append(out)
    return written


def dump_documents(stdout, manifest, doc):
    """The @@PANEL/@@W stream, as the documents lumilang/uicheck.py reads.

    Split out of write_dumps() because the scenario runner needs the documents
    without the names write_dumps() gives them: a scenario's dumps are named
    after the step that produced them, not after the geometry, because a
    scenario is one panel and ten screens rather than one screen at four
    panels. One parser either way - the format is lumilang/TREEDUMP.md's and two
    readers of it would be one reader too many."""
    out, panel, widgets, templates, cur_tmpl, routes = [], None, [], [], None, None

    def flush():
        if panel is not None:
            out.append({"panel": panel, "doc": doc, "manifest": manifest,
                        "widgets": widgets, "templates": templates,
                        "routes": routes or {"routes": 0, "short": []}})

    for line in stdout.splitlines():
        if line.startswith("@@PANEL "):
            flush()
            panel, widgets, templates, cur_tmpl, routes = json.loads(line[8:]), [], [], None, None
            panel["classes"] = [c for c in panel["classes"].split(",") if c]
        elif line.startswith("@@W "):
            widgets.append(json.loads(line[4:]))
        elif line.startswith("@@TEMPLATE "):
            # One item's template, laid out once at its own origin -
            # lumilang/TREEDUMP.md "The item template". The `@@TW` lines that
            # follow belong to this block, up to the next `@@TEMPLATE` or
            # the stream's end.
            cur_tmpl = json.loads(line[11:])
            cur_tmpl["widgets"] = []
            templates.append(cur_tmpl)
        elif line.startswith("@@ROUTE "):
            routes = json.loads(line[8:])
        elif line.startswith("@@TW "):
            if cur_tmpl is not None:
                cur_tmpl["widgets"].append(json.loads(line[5:]))
    flush()
    return out


# --------------------------------------------------------------------------
# the state a render is given
# --------------------------------------------------------------------------
# @req PLG-21
#
# lumilang/engine/lumilang.c's parse_doc() treats a state that will not parse as an
# ABSENT state, deliberately: a device with a corrupt state should draw its
# document rather than nothing. Here that is silent wrongness instead - an
# unparseable `--state` renders every binding empty and exits 0 (#709) - so
# the argument is resolved and checked before the renderer sees it. A path is
# accepted as well as the JSON because the tree's other two renderers
# (lumilang/render_harness, lumilangcheck.js) take a path.

# Linux caps one argv entry at MAX_ARG_STRLEN (128 KiB) however large ARG_MAX
# is, and the state travels as one argument. Under it, with room for the flag.
STATE_ARGV_MAX = 120_000

# These messages are about JSON, so they name JSON's types: a reader told a
# state is "not a NoneType" has to translate before they can act.
JSON_TYPES = {type(None): "null", bool: "a boolean", int: "a number",
              float: "a number", str: "a string", list: "an array"}


def json_type(v):
    return JSON_TYPES.get(type(v), type(v).__name__)


def read_state_file(arg):
    """(contents, None) when `arg` names a readable file, else (None, why not).

    The second half is a sentence about *this* path, because "does not exist"
    about a directory that does exist is the same wrong-and-confident answer
    this whole change is against.
    """
    # Long inline JSON reaches here as a "path", and echoing all of it back
    # buries the JSON error underneath it.
    shown = arg if len(arg) <= 120 else f"{arg[:100]}... ({len(arg)} chars)"
    try:
        p = Path(arg)
        if not p.is_file():
            return None, (f"{shown} is not a readable file" if p.exists()
                          else f"{shown} does not exist")
        return p.read_text(), None
    except UnicodeDecodeError:         # before ValueError, which it subclasses
        return None, f"{shown} is not UTF-8 text, so it is not a state file"
    except ValueError:                 # NUL byte, or otherwise not a filename
        return None, "not a usable path"
    except OSError as e:               # too long a name, or unreadable
        return None, f"{shown}: {e.strerror}"


def state_text(arg, flag):
    """(JSON text, the object it parses to) for a `--state`-shaped argument,
    which is either a state file or the JSON itself.

    Every check a state gets that does not need a document lives here: this
    is where both spellings converge, and the only place both are reached
    when `--doc` is absent.
    """
    from_file, as_path = read_state_file(arg)
    text = arg if from_file is None else from_file
    try:
        state = json.loads(text)
    except json.JSONDecodeError as e:
        if from_file is not None:
            raise Refused(f"{flag}: {arg} is not JSON, so nothing would "
                          f"reach the render.\n  {e}") from None
        raise Refused(
            f"{flag} is neither a state file nor JSON, so nothing would "
            f"reach the render.\n"
            f"  as a path: {as_path}\n"
            f"  as JSON:   {e}\n"
            f"  It takes either - a path to a state file, or the state "
            f"JSON itself.") from None
    if not isinstance(state, dict):
        raise Refused(f"{flag}: a state is a JSON object, not {json_type(state)}"
                      f" - a binding reads it by key, so nothing would reach "
                      f"the render.")
    return text, state


# lumilang_expr.inc's own identifiers, never a state key.
EXPR_WORDS = {"i", "total", "g.uptime", "cos", "sin", "min", "max", "clamp", "floor",
              "ceil", "round", "abs", "pow", "rand", "fixed", "pad", "wrap", "map", "atan2", "hypot", "sqrt", "sign",
              "log10", "tan", "asin", "acos"}


NAME_IN_VALUE = re.compile(r"(?<![\w.])[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)*")
QUOTED_IN_VALUE = re.compile(r"'((?:[^'\\]|\\.)*)'")


def value_names(text):
    """The state names a value string reads: the identifiers inside its braces, and inside the braces of its quoted texts."""
    names, at = set(), 0
    while True:
        at = text.find("{", at)
        if at < 0:
            return names
        if at and text[at - 1] == "\\":
            at += 1
            continue
        end, depth, quote = at + 1, 1, False
        while end < len(text) and depth:
            c = text[end]
            if c == "\\":
                end += 1
            elif c == "'":
                quote = not quote
            elif not quote:
                depth += (c == "{") - (c == "}")
            end += 1
        body = text[at + 1:end - 1]
        for quoted in QUOTED_IN_VALUE.findall(body):
            names |= value_names(quoted)
        names |= set(NAME_IN_VALUE.findall(QUOTED_IN_VALUE.sub("", body))) - EXPR_WORDS
        at = end


def bound_keys(v, out=None):
    """Every top-level state key a document reads: a `$` where a control writes back, and every name a value string
    (`"{note}"`, `"{a > 1 ? 'x' : 'y'}"`) references."""
    out = set() if out is None else out
    if isinstance(v, str):
        out |= value_names(v)
    elif isinstance(v, dict):
        k = v.get("$")
        if isinstance(k, str) and k and not k.startswith("."):
            out.add(k)
        for x in v.values():
            bound_keys(x, out)
    elif isinstance(v, list):
        for x in v:
            bound_keys(x, out)
    return out


def instance_ids(doc):
    """The ids of component instances (a `type` naming a component, or a
    library's `alias.name`): state `<id>.<name>` is what their bodies read
    as `<name>` (#1008)."""
    comps, out, stack = doc.get("components") or {}, set(), [doc]
    while stack:
        x = stack.pop()
        if isinstance(x, dict):
            t = x.get("type")
            if isinstance(t, str) and (t in comps or "." in t) and isinstance(x.get("id"), str):
                out.add(x["id"])
            stack.extend(x.values())
        elif isinstance(x, list):
            stack.extend(x)
    return out


def check_state_binds(doc_path, state, flag):
    """Refuse a state no binding in this document reads.

    Such a state draws exactly what no state draws, with nothing in the
    output to tell the two apart - #709's silence by another route. This is
    also the first thing to open the document, so it owns `--doc`'s own errors.
    """
    try:
        doc = json.loads(Path(doc_path).read_text())
    except OSError as e:
        raise Refused(f"--doc {doc_path}: {e.strerror}") from None
    except json.JSONDecodeError as e:
        raise Refused(f"--doc {doc_path} is not JSON: {e}") from None
    if not isinstance(doc, dict) or "root" not in doc:
        raise Refused(f"--doc {doc_path} is not a LumiLang document (the schema "
                      f"requires lumilang, id and root), so {flag} cannot be "
                      f"checked against it.\n"
                      f"  node node_modules/.bin/lumilangcheck {doc_path}")
    bound = bound_keys(doc)
    # An empty set is far likelier to be a gap in the walk than a document
    # that truly reads nothing, and refusing on it would make this check the
    # confidently-wrong answer it exists to prevent. Say so and render.
    if not bound:
        print(f"warning: no binding found in {doc_path}, so {flag} was not "
              f"checked against it", file=sys.stderr)
        return
    scoped = instance_ids(doc)
    if not any(k in bound or ("." in k and k.split(".")[0] in scoped) for k in state):
        raise Refused(
            f"{flag} binds nothing in {doc_path}, so it would not change the "
            f"picture.\n"
            f"  the document reads: {', '.join(sorted(bound))}\n"
            f"  this state declares: "
            f"{', '.join(sorted(state)) or '(nothing)'}\n"
            f"  Drop {flag} if that is what you meant.")


def render_state_args(a):
    """The `--state`/`--again-state` arguments for the render binary, each
    resolved and checked against the document it will be drawn with
    (`--again-doc` makes that a different document for the second render).

    Called before the build rather than after: a state that cannot reach the
    render is a refusal worth having in milliseconds, not behind a compile.
    """
    out = []
    for flag, arg, doc in (("--state", a.state, a.doc),
                           ("--again-state", a.again_state,
                            a.again_doc or a.doc)):
        if not arg:
            continue
        text, state = state_text(arg, flag)
        nbytes = len(text.encode())
        if nbytes > STATE_ARGV_MAX:
            raise Refused(
                f"{flag}: {nbytes} bytes is past the {STATE_ARGV_MAX} this can "
                f"pass on a command line - the renderer takes the state as an "
                f"argument, and the kernel caps a single one at 128 KiB. "
                f"Render a smaller slice of the state.")
        if doc:
            check_state_binds(doc, state, flag)
        out += [flag, text]
    return out


GLOBALS_JSON = ROOT / "lumilang-tools" / "packages" / "lumilangcheck" / "globals.json"


def render_globals_args(a):
    """`--globals`: the host keys to feed, each listed in globals.json and in its range, and declared by the
    document - checked here for a --doc, by the renderer for a plugin's view once built (UI-89)."""
    if not a.globals:
        return []
    import difflib
    text, given = state_text(a.globals, "--globals")
    keys = json.loads(GLOBALS_JSON.read_text())["keys"]
    declared = {}
    if a.doc:
        try:
            declared = json.loads(Path(a.doc).read_text()).get("globals") or {}
        except (OSError, json.JSONDecodeError, AttributeError):
            declared = {}
    for k, v in given.items():
        spec = keys.get(k)
        if spec is None:
            near = difflib.get_close_matches(k, keys, n=1)
            raise Refused(f"--globals: '{k}' is no global a panel provides"
                          + (f" - did you mean '{near[0]}'?" if near else ""))
        if a.doc and k not in declared:
            raise Refused(f"--globals: {a.doc} does not declare '{k}' in `globals`, "
                          f"so it would not change the picture")
        if isinstance(v, (int, float)) and not isinstance(v, bool) and not spec["min"] <= v <= spec["max"]:
            raise Refused(f"--globals: '{k}' runs {spec['min']}..{spec['max']}, not {v}")
    return ["--globals", text] + ([] if a.doc else ["--globals-declared", ",".join(given)])


def build_render(a):
    """Compile and link tier 2 for `a`'s set; returns (render binary, its density argv, compiled count)."""
    depth, tag, more_srcs, more_flags, more_argv = density_parts(a.density == 2)
    if getattr(a, "android_colour", False):   # @req APP-28 the Android libraries' LVGL, for the widgets' reference pictures
        depth, tag = "android-2x" if a.density == 2 else "android", tag + "-colour32"
    lib = build_lvgl(quiet=True, depth=depth)
    ids = [a.plugin] + list(a.with_ or [])
    name, dump_srcs = lumilangdump_opt(a, "t2-" + "-".join(ids) + tag)
    name, records = records_parts(name)
    _, _, srcs, incs, _, per_src, extra = compose(ids, name)
    # lumilang.c reads its document through luminode (FMT-2), so the parser and its
    # two generated tables come with it. Tier 3's compose() picks them up from
    # PANEL_SRCS; this tier names its own sources, so it has to name these.
    core = ("lumilang.c", "lumilang_dump.c", "luminode.c", "luminode_merge.c", "generated/lumilang_words.c", "generated/lumilang_value.c")
    srcs = srcs + list(map(ENGINE.joinpath, core)) + view_sources() + [
                   ENGINE / "lumibundle.c", PORT_HOST / "lumibundle_host.c",
                   WEB / "driver" / "host_render.c",
                   HOST / "render" / "png_write.c"] + theme_sources() + more_srcs + dump_srcs
    srcs = list(dict.fromkeys(srcs))   # the same file twice is a link error
    # BOARD_IO's headers: epd_frame.h takes the four-colour codes from the controller's own header.
    flags = (base_flags(incs + ENGINE_INCS + [lwjson_dir(), mdi_dir(), screens_dir(), BOARD_IO / "include"]) + lv_flags(depth) + more_flags + records
             + debug_flags(dump_srcs) + MONO_FLAGS)
    units = [(s, f"{name}__{s.stem}", per_src.get(s, [])) for s in srcs]
    objs, built = compile_all(units, flags, BUILD / "t2" / name, a.plugin)
    exe = BUILD / "t2" / name / "render"
    # rpath rather than an install: the .so lives in the build tree and is
    # rebuilt from source by this script, so a copy anywhere else would be a
    # second answer to which LVGL this is.
    link(objs, exe, extra=[str(lib), "-pthread",
                           f"-Wl,-rpath,{lib.parent}"] + extra)
    return exe, more_argv, built


def render_argv(a, exe, more_argv, state_args):
    argv = [str(exe), "--size", a.size, "--dpi", str(a.dpi),
            "--shape", a.shape, "--ticks", str(a.ticks),
            "--nav", a.nav, "--scale", str(a.scale),
            "--tick", str(a.tick), "--seed", str(a.seed)] + more_argv
    if not a.app and a.with_:
        # With more than one app in the set, "the home app" is a coin toss.
        # Say which one is being asked for.
        argv += ["--app", a.plugin]
    if a.png:
        argv += ["--png", a.png]
    argv += state_args
    if a.app:
        argv += ["--app", a.app]
    for e in a.emit or []:
        argv += ["--emit", e]
    if a.doc:
        argv += ["--doc", str(panelformat.emitted(a.doc))]   # FMT-25: the renderer reads paint from `style`, the checker moves it
    for sc in a.scroll or []:
        argv += ["--scroll", sc]
    if a.again:
        argv += ["--again"]
    if a.again_doc:
        argv += ["--again-doc", str(panelformat.emitted(a.again_doc))]
    if a.no_tree:
        argv += ["--no-tree"]
    return argv


def run_timed(argv, a):
    """(result, seconds) of a built binary run with `a`'s theme."""
    t1 = time.time()
    return subprocess.run(argv, capture_output=True, text=True, env=theme_env(a)), time.time() - t1


def cmd_render(a):
    """Draw one plugin's view - out of a set that may hold several.

    A view is not always a plugin on its own. The launcher draws a tile per
    app in the image, so asking what it looks like means composing it *with*
    the apps; `--with samsung-tv` is that, and without it the launcher renders
    an empty screen that is correct and useless. The set is resolved by plugc,
    so a combination it would refuse for the device is refused here too.
    """
    state_args = render_state_args(a) + render_globals_args(a)
    t0 = time.time()
    exe, more_argv, built = build_render(a)
    build_s = time.time() - t0
    r, run_s = run_timed(render_argv(a, exe, more_argv, state_args), a)
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    if a.dump:
        for path in write_dumps(a.plugin, r.stdout, a.dump):
            print(f"wrote {path}")
    print(f"tier 2: build {build_s:.2f}s ({built} compiled), "
          f"run {run_s * 1000:.0f}ms, geometries {a.size}")
    return r.returncode


RENDER_BUILD_KEYS = ("plugin", "with_", "density", "lumilangdump")


def renderer(*argv):
    """`render` built once for `argv` (plugin and flags); returns draw(*more) -> CompletedProcess,
    one render per call with `more` added and no rebuild; a refusal is exit 2, as on the command line.
    @req CI-12"""
    ap = parser()
    base = ap.parse_args(["render", *argv])
    exe, more_argv, _ = build_render(base)

    def draw(*more):
        a = ap.parse_args(["render", *argv, *more])
        if any(getattr(a, k) != getattr(base, k) for k in RENDER_BUILD_KEYS):
            raise Refused(f"renderer: {' '.join(more)} changes the build; start another renderer")
        try:
            state_args = render_state_args(a) + render_globals_args(a)
        except Refused as e:
            return subprocess.CompletedProcess(more, 2, "", f"refused: {e}\n")
        r, _ = run_timed(render_argv(a, exe, more_argv, state_args), a)
        if a.dump and r.returncode == 0:
            write_dumps(a.plugin, r.stdout, a.dump)
        return r
    return draw


# --------------------------------------------------------------------------
# tier 2b: the OS
# --------------------------------------------------------------------------

# What the OS tier compiles, read out of the panel's own CMakeLists.txt.
#
# The first version of this was a literal list of thirteen file names here, and
# it was wrong within a day: lumilang-layout added navbar.c, ui_settings.c,
# gesture.c and panel_gesture.c to the application and the OS build stopped
# linking, with nothing to say why beyond an undefined symbol. That is the
# second-manifest failure component_parts() exists to avoid, committed by the
# file that avoids it - so the list now comes from the one place that already
# declares it, and a file added to the panel joins this tier by being added to
# the panel.
#
# The panel's CMakeLists is not shaped like a component's: it builds PANEL_SRCS
# with set() and then appends a different tail depending on $PANEL_SIM. This
# tier is the *hardware* path, so it takes the base list and the else() branch,
# which is the branch the emulator never takes and the reason the tier exists.
PANEL_SET_RE = re.compile(r'set\(PANEL_SRCS\s+((?:\s*"[^"]+")+)\s*\)')
PANEL_APPEND_RE = re.compile(r'else\(\)(.*?)endif\(\)', re.S)

# Replaced rather than shimmed, and each for its own reason. panel_display.c is
# 397 lines of esp_lcd, two touch controllers and an RGB bus; board_qemu.c is
# the same shape for the emulator's framebuffer; sim_control.c is the bench's
# control channel and is compiled only when PANEL_SIM is set, which this tier
# does not set. board.h is the line the project already draws between portable
# application code and what the pixels land on, and the host answers it in
# plugin/host/board/host_board.c.
# ctrl_channel.c joins them for a different reason from the other three, and
# it is worth stating rather than leaving as a fourth name in a list. It is not
# hardware-specific at all - that is the whole point of LAB-13, and it is why
# it moved out of the PANEL_SIM branch and into the base list. What collides is
# the *pointer*: it defines g_board_pointer, and so does
# plugin/host/board/host_board.c, because the host tier is its own board. The
# host tier already has a drive surface with the same shape in
# plugin/host/os/host_scenario.c, which writes that same struct, so what is
# replaced here is a channel and not a capability.
OS_REPLACED = ["panel_display.c", "panel_input.c", "board_qemu.c", "sim_control.c",
               "ctrl_channel.c",
               "panel_chain.c",  # NVS and otadata; panel_ota.c's weak no-ops stand in. @req OTA-11
               "plug_verify.c",  # PSA, which host and Android lack; panel_ota.c calls it on a target only. @req PLG-108
               # The part= drivers: they read a chip over I2C, which this host has none of. @req DEV-67 @req PWR-8
               "aht20.c", "sht4x.c", "climate.c", "light_sensor.c", "presence.c",
               "power_ina226.c", "power_gauge.c", "power_pmic.c", "power_charger.c"]

# Nothing. lumilang_dump.c used to be here: the firmware carried the widget-tree
# dumper only when PANEL_SIM was set, so the host tier had to add it back by
# name. It is now in PANEL_SRCS unconditionally - a board that cannot be asked
# what is on its screen is the gap LAB-13 exists to close - so this tier picks
# it up from the one declaration like everything else. Kept as an empty list
# rather than deleted, because the next file in this position wants the
# argument above it.
OS_EXTRA = []


def os_sources(ctrl="fake"):
    """The hardware path's sources, from panel/main/CMakeLists.txt. ctrl="real"
    keeps ctrl_channel.c (host_board.c's pointer and stubs are weak for it)."""
    cm = PANEL_MAIN / "CMakeLists.txt"
    text = cm.read_text()
    m = PANEL_SET_RE.search(text)
    if not m:
        raise Refused(
            f"{cm.relative_to(ROOT)} no longer sets PANEL_SRCS the way the OS "
            f"tier reads it. That list is the one declaration of what the "
            f"panel is made of, and harness.py deliberately has no second "
            f"copy - so this needs the parser updated, not a list pasted here.")
    names = re.findall(r'"([^"]+)"', m.group(1))
    tail = PANEL_APPEND_RE.search(text)
    if tail:
        names += re.findall(r'"([^"]+)"', tail.group(1))
    replaced = [n for n in OS_REPLACED if not (ctrl == "real" and n == "ctrl_channel.c")]
    out = [n for n in names if n not in replaced] + OS_EXTRA
    missing = [n for n in out if not (PANEL_MAIN / n).exists()]
    if missing:
        raise Refused(f"panel/main/CMakeLists.txt names {missing}, which is "
                      f"not in {PANEL_MAIN.relative_to(ROOT)}.")
    return out + [str(p) for p in engine_sources()]   # absolute: PANEL_MAIN / an absolute path is that path


ENGINE_SET_RE = re.compile(r'set\(LUMILANG_ENGINE_SRCS\s+((?:\s*"[^"]+")+)\s*\)')


def engine_sources():
    """The LumiLang engine's sources, from lumilang/engine/sources.cmake (the list the panel's build appends)."""
    listing = ENGINE / "sources.cmake"
    m = ENGINE_SET_RE.search(listing.read_text())
    if not m:
        raise Refused(f"{rel(listing)} no longer sets LUMILANG_ENGINE_SRCS the way the host tiers read it.")
    paths = [ENGINE / n for n in re.findall(r'"([^"]+)"', m.group(1))]
    missing = [rel(p) for p in paths if not p.exists()]
    if missing:
        raise Refused(f"{rel(listing)} names {missing}, which do not exist.")
    return paths


# The token model, the compiled faces and the compiled icons. Tier 2 draws a
# document without booting the OS, so it does not go through os_sources(); it
# still needs exactly the same assets, or a render would be a picture no panel
# shows. Read out of the same PANEL_SRCS rather than listed again here, for the
# reason os_sources() gives at length. @req UI-11
def view_sources():
    """panel/main's files a tier-2 render links for a view: this build's and tools/wasmsim's one list (#3741: plug_view.c
    gained theme_choice.c here and not there)."""
    return [PANEL_MAIN / n for n in ("navbar.c", "builtin_doc.c", "plug_doc.c", "plug_view.c", "theme_choice.c")]


def theme_sources():
    return ([p for p in engine_sources() if p.parent.name == "theme"]
            + [PANEL_MAIN / n for n in os_sources() if n.startswith("images/")])


# The renderer's --density 2 (lumilang.h's LUMILANG_DENSITY): its 2x faces and the
# flag, in a -2x build of its own. No firmware build, and no 1x one, names either.
DENSITY_FLAGS = ["-DLUMILANG_DENSITY=1"]
# @req UI-96. Every mono face option linked, $LUMILANG_MONO_FACES picking one (theme/lumilang_fonts.h).
MONO_FLAGS = ["-DLUMILANG_MONO_ALL=1"]


def hidpi_sources():
    return sorted((WEB / "driver" / "hidpi" / "fonts").glob("*_2x.c"))


def density_parts(twice):
    """What a --density 2 build adds to a renderer, for a caller to append blind:
    (LVGL depth, binary suffix, sources, compile flags, run args); all empty at 1x."""
    if not twice:
        return None, "", [], [], []
    return "2x", "-2x", hidpi_sources(), DENSITY_FLAGS, ["--density", "2"]


# Which theme a render is of. The renderer reads these from the environment
# (lumilang/engine/theme/lumilang_theme.c, lumilang_theme_init) because that is the one
# way to say it that needs no #ifdef HOST in panel/main - on a device getenv()
# returns NULL for all four and the compiled default stands, which is exactly
# what PLG-30 asks for.
def theme_env(a):
    env = dict(os.environ)
    if getattr(a, "theme", None):
        env["LUMILANG_THEME"] = a.theme
    if getattr(a, "tint", None):
        env["LUMILANG_THEME_SEED"] = a.tint
    if getattr(a, "display", None):
        env["LUMILANG_THEME_DISPLAY"] = a.display
    if getattr(a, "palette", None):
        env["LUMILANG_THEME_PALETTE"] = a.palette
    if getattr(a, "epd", False):
        env["HOST_EPD"] = "1"
    return env


class RecordsBuild(argparse.Action):
    """`os --records`: LUMILANG_RECORDS=1 as it parses, so build_os() and the scenario runner's builds read it."""
    def __call__(self, parser, namespace, values, option_string=None):
        os.environ["LUMILANG_RECORDS"] = "1"


def add_os_options(s):
    """Add tier 2b's own --os flags to its subparser (add_theme_options's
    colour flags are added separately, by main(), the same way render's are)."""
    s.add_argument("--app", help="compose the set around this app rather than "
                                 "around the set's home screen")
    s.add_argument("--with", dest="with_", action="append", metavar="PLUGIN",
                   help="compose these into the set too (repeatable)")
    s.add_argument("--open", metavar="ID",
                   help="open this app after the boot has settled")
    s.add_argument("--manifest", metavar="URL=BODY",
                   help="what the update page serves. host_os.c has taken "
                        "this since the OS tier landed and nothing could "
                        "pass it, so the whole update path - the watch task "
                        "and the update screen - was a scenario nobody could "
                        "reach from here")
    s.add_argument("--max-nodes", type=int, metavar="N",
                   help="the widget ceiling this board states (CAP-1). "
                        "Without it the renderer derives one from the pool; "
                        "with it, a document over the number is refused and "
                        "the screen that is up stays up")
    s.add_argument("--ap", action="append", metavar="SSID[:RSSI[:open]]",
                   help="a network the radio can see (repeatable). Without "
                        "one the scan answers ESP_ERR_NOT_FOUND, which is "
                        "'nobody said what is here' and not an empty list")
    s.add_argument("--screen", choices=("boot", "wifi"),
                   help="leave one of the panel's own screens on the glass "
                        "after the boot has settled, so it can be "
                        "photographed and graded like an app's view")
    s.add_argument("--size", default="320x240", metavar="WxH",
                   help="the panel the scenario says this board has")
    s.add_argument("--shape", default="rect", choices=("rect", "round"))
    s.add_argument("--epd", action="store_true",
                   help="a 1-bit e-paper board (HOST_EPD=1): the frame goes "
                        "through panel/main/epd_frame.h; the PNG is the packed "
                        "frame, a pixel that was neither black nor white red (UI-96)")
    s.add_argument("--settle", type=int, default=3000, metavar="MS",
                   help="harness milliseconds to run the boot for; no wall "
                        "time is spent, the clock is the harness's")
    s.add_argument("--version", default="0.1.0+hosted",
                   help="what esp_app_get_description() says this image is")
    s.add_argument("--fresh", action="store_true",
                   help="a board the probe has never measured: no stored "
                        "configuration, so the boot waits on the console")
    s.add_argument("--no-creds", action="store_true",
                   help="no Wi-Fi credentials, so the board comes up on the "
                        "screen that fixes that")
    s.add_argument("--join", action="store_true",
                   help="the network answers; without it the radio is on and "
                        "nothing associates, which is the default because an "
                        "unscripted outcome is a refusal")
    s.add_argument("--probation", action="store_true",
                   help="an image the bootloader has not been told about yet "
                        "(OTA-4)")
    s.add_argument("--png", help="write PREFIX-WxH.png")
    s.add_argument("--dump", help="write PREFIX-WxH.json, in the format "
                                  "lumilang/TREEDUMP.md defines")
    # @req LAB-6
    s.add_argument("--scenario", metavar="FILE",
                   help="run a scenario instead of taking one picture: a file "
                        "of steps, inputs and expectations, which is what "
                        "makes the test writable by whoever designed the "
                        "screen. See plugin/host/scenarios/README.md")
    s.add_argument("--build-only", action="store_true",
                   help="with --scenario: compile its images and run nothing, so steps that run its images side by "
                        "side find them built instead of each compiling them at once")
    s.add_argument("--out", metavar="DIR", default="scenario-out",
                   help="where a scenario's per-step PNGs and tree dumps go")
    s.add_argument("--watchdog", type=int, default=20, metavar="SECONDS",
                   help="wall-clock ceiling on the settle. LVGL halts in "
                        "while(1) when its pool runs out rather than "
                        "returning NULL, so without this an OS that ran out "
                        "of heap looks like a hang instead of a result")
    s.add_argument("--no-tree", action="store_true")
    s.add_argument("--records", action=RecordsBuild, nargs=0,
                   help="the records-only engine every build is, in a set "
                        "of its own (LUMILANG_RECORDS=1 in the environment says "
                        "the same; UI-157)")
    # @req UI-18
    s.add_argument("--rotate", action="store_true",
                   help="after boot settles, apply one live quarter-turn the "
                        "way ui_settings.c's rotation field does and check what "
                        "the app already on the glass does about it - "
                        "see host_os.c")


def add_theme_options(s):
    """Say which theme, or get the compiled default.

    Separate from --seed, which is the renderer's PRNG for ambient motion and
    has nothing to do with colour. Two things called seed in one command line
    is a mistake waiting to be made, so the colour one is --tint here."""
    s.add_argument("--theme", metavar="DIRECTION-MODE",
                   help="hearth-dark, hearth-light, hearth-night, ...")
    s.add_argument("--tint", metavar="HEX",
                   help="the colour a person picked, #rrggbb; the sixteen "
                        "tokens are derived from it")
    s.add_argument("--display", choices=("colour", "grey", "mono", "palette"),
                   help="what the glass is: 565, 4-bit grey e-paper, 1-bit "
                        "e-paper (also the high-contrast theme), colour e-paper")
    s.add_argument("--palette", help="which e-paper palette, with --display palette")


def bindings():
    """The platform boundary, as plugin/host/platform/bindings.json states it.

    The same role capability.json plays for a plugin's doubles, one level
    down: it is the written-down surface, so `doctor` can say what is doubled
    and test_boundaries.py can fail a double that drifts from it in either
    direction."""
    if not BINDINGS.exists():
        raise Refused(f"{BINDINGS.relative_to(ROOT)} is missing; the OS tier "
                      f"has no statement of what it stands in for.")
    return json.loads(BINDINGS.read_text())["list"]


def compose_os(ids, name, net="fake", keep="fake", driver="host_os.c",
               ctrl="fake", python="fake", broker=True):
    """The set, plus the operating system that runs it.

    Everything about the plugin half is compose()'s, unchanged - the same
    resolver, the same generated table, the same capability doubles - so a set
    the device would refuse is refused here too. What is added is panel/main
    and what is taken away is the parts of the harness core the OS replaces:

    host_plug.c is the *test* harness's runtime driver (hp_boot, hp_open, the
    assertions). The OS has its own - app_main() - and linking both would mean
    two things calling plug_set_render() and a coin toss about which one drew.

    host_console.c is the recording leaf under cap_control. The OS carries the
    real console strip in net_console.c, and both define net_console_log(), so
    the OS tier takes the real one: a note written by a plugin on this tier
    lands on the panel, which is where it lands on a board.
    """
    res, setdir, srcs, incs, fakes, per_src, extra = compose(
        ids, name, net=net, keep=keep, python=python, broker=broker)
    drop = {HOST / "core" / "host_plug.c", HOST / "core" / "host_console.c"}
    srcs = [s for s in srcs if s not in drop]
    srcs += [PANEL_MAIN / f for f in os_sources(ctrl)]
    firmware_headers.write(["panel"])   # board_*.h and setup_fields.inc are not committed (CI-42)
    incs += ENGINE_INCS + [lwjson_dir(), mdi_dir(), screens_dir()]
    srcs += [PORT_HOST / "lumibundle_host.c"]   # builtin_doc.c (PANEL_SRCS) reads the screens through it - @req FMT-31
    srcs += [PLUGINFS_SRC]  # plug_requires.c (PANEL_SRCS) calls pluginfs_find() - @req PLG-47
    srcs += [READING / "reading.c"]   # ctrl_channel.c reports the readings - @req DEV-67
    srcs += [BOARD_FP / "bfp_core.c"]   # panel_fp.c - @req HW-37
    incs += [BOARD_FP / "include"]
    srcs += [BOARD_IO / "board_io_st7701.c"]   # panel_setup.c's ST7701 check - @req HW-64
    srcs += [BOARD_IO / "board_io_orient.c", BOARD_IO / "board_io_power.c", BOARD_IO / "board_io_out.c", BOARD_IO / "board_io_part.c", BOARD_IO / "board_io_wake.c"]   # rotation (HW-70), pwr= (HW-83), out= (HW-172), wake= (HW-173)
    srcs += [BOARD_IO / "board_io_letter.c"]   # the display test's letter F (UI-118)
    srcs += [BOARD_IO / "board_io_backlight.c", BOARD_IO / "board_io_select.c"]   # how the light dims (HW-198); panel_darkens() names the controller's family
    incs += [BOARD_IO / "include"]
    # `driver` is which main() this build gets. host_os.c boots the OS once and
    # photographs it; host_scenario.c boots it and then uses it. They share
    # host_os_env.c rather than a second copy of the board description, and
    # they cannot share a build directory - two mains in one link is a link
    # error and the object cache is keyed on the set name, so the caller adds
    # the driver to it.
    srcs += [HOST / "board" / "host_board.c", HOST / "os" / driver,
             HOST / "os" / "host_os_env.c",
             HOST / "render" / "png_write.c"] + ([cjson_c()] if driver == "host_scenario.c" else [])
    srcs += sorted((HOST / "platform").glob("*.c"))
    # The same file twice is a link error: panel/main's own CMakeLists names lumilang.c, which tier 2 also adds.
    srcs = list(dict.fromkeys(srcs))
    incs = [HOST / "platform", HOST / "board", HOST / "os", PLUGINFS_INCLUDE] + incs
    if python == "real" and "cap_python" in res["components"]:   # as cap_python's CMake sets it build-wide (PLG-102)
        per_src = {src: list(per_src.get(src, [])) + ["-DPANEL_PYTHON=1"] for src in srcs}
    return res, setdir, srcs, incs, fakes, per_src, extra


def records_parts(name):
    """(set name, flags) of the records-only engine when LUMILANG_RECORDS=1 (UI-157); its own name keeps its objects apart."""
    if os.environ.get("LUMILANG_RECORDS") != "1":
        return name, []
    return name + "-records", ["-DLUMILANG_RECORDS=1", "-DLV_USE_CHART=0"]   # as a records image builds LVGL (the lumilang component)


def build_os(ids, name, driver="host_os.c", density=1, ctrl="fake", broker=True):
    """Compile panel/main plus a set plus one driver, and hand back the binary.

    Shared by `os` and by the scenario runner, which needs the same build with
    a different main() on the end of it. Everything about which sources those
    are is compose_os()'s; what is here is the flags this tier adds to
    tier 2's and the rpath that points the result at the LVGL this script
    built, rather than at one somebody installed. `density` 2 is the Android
    app's libpanel2x.so: LUMILANG_DENSITY, its 2x faces and LVGL (DEV-19); `ctrl`
    "real" keeps ctrl_channel.c, whose announce a scenario then prints."""
    t0 = time.time()
    depth, tag, more_srcs, more_flags, _ = density_parts(density == 2)
    library = build_lvgl(quiet=True, depth=depth)
    name, records = records_parts(name + tag + ("-ctrl" if ctrl == "real" else "") + ("" if broker else "-nobroker"))
    res, setdir, srcs, incs, fakes, per_src, extra = compose_os(ids, name,
                                                               driver=driver, ctrl=ctrl, broker=broker)
    srcs = srcs + [ROOT / "panel" / "test" / "lvglcmp" / "cmp_heap.c"] + more_srcs   # LumiLang's heap as the RAM census counts it (CAP-6)
    flags = base_flags(incs) + lv_flags(depth) + MONO_FLAGS + records + more_flags + ["-DPANEL_UPDATE_CHANNEL=1", "-DHAND_GATE_OFF=1"]   # as CMake sets it build-wide (OTA-18); the host's taps are a hand (SEC-63)
    units = [(s, f"{name}__{s.stem}", per_src.get(s, [])) for s in srcs]
    objs, built = compile_all(units, flags, BUILD / "os" / name, "os")
    exe = BUILD / "os" / name / "os"
    link(objs, exe, extra=[str(library), "-pthread", f"-Wl,-rpath,{library.parent}",
                           "-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=strdup"] + extra)
    return exe, time.time() - t0, built, res


def _os_argv(exe, w, h, a):
    """Assemble host_os's argv from cmd_os's parsed --os flags."""
    argv = [str(exe), "--size", f"{w}x{h}", "--shape", a.shape,
            "--settle", str(a.settle), "--version", a.version,
            "--watchdog", str(a.watchdog)]
    if a.png:
        argv += ["--png", a.png]
    if a.fresh:
        argv += ["--fresh"]
    if a.no_creds:
        argv += ["--no-creds"]
    if a.join:
        argv += ["--join"]
    if a.probation:
        argv += ["--probation"]
    if a.open:
        argv += ["--app", a.open]
    if a.screen:
        argv += ["--screen", a.screen]
    for ap in (a.ap or []):
        argv += ["--ap", ap]
    if a.max_nodes:
        argv += ["--max-nodes", str(a.max_nodes)]
    if a.manifest:
        argv += ["--manifest", a.manifest]
    if a.no_tree:
        argv += ["--no-tree"]
    if a.rotate:
        argv += ["--rotate"]
    return argv


def cmd_os(a):
    """Boot the OS on this machine and photograph what it put on the screen.

    Not a faster version of something the emulator does. The emulator boots
    one image on one machine with one panel; this boots the same sources at
    whatever geometry is asked for, with the store, the radio, the update page
    and the clock all being things a scenario decided - which is how the
    unprovisioned path, the image on probation and the network that never
    answers become states a person can look at rather than states somebody
    has to arrange hardware to reach.
    """
    if a.scenario:
        # A different question, so a different driver and a different judge.
        # See plugin/host/scenario.py.
        import scenario as scenario_mod
        return scenario_mod.run(sys.modules[__name__], a.scenario, a.out, a.build_only)
    if a.app:
        ids = [a.app]
    else:
        # The set's home screen, because the OS's boot ends in plug_home() and
        # a set with no app renders main.c's EMPTY_VIEW - which is correct,
        # and a picture of nothing.
        _, plugins, _ = plugc.load()
        ids = [pid for pid, p in sorted(plugins.items()) if p.get("home")]
        if not ids:
            ids = [pid for pid, p in sorted(plugins.items())
                   if p.get("kind") == "app"][:1]
        if not ids:
            raise Refused("this tree has no app plugin, so the OS would boot "
                          "to its empty view. Name one: harness.py os --app ID")
    # --with adds to that rather than replacing it, the same way it does for
    # `render`: what a home screen looks like is a question about what else is
    # in the image.
    ids += [p for p in (a.with_ or []) if p not in ids]
    name = "os-" + "-".join(ids)
    exe, build_s, built, res = build_os(ids, name)

    w, h = 0, 0
    try:
        w, h = (int(v) for v in a.size.lower().split("x"))
    except ValueError:
        raise Refused(f"not a geometry: {a.size}") from None

    argv = _os_argv(exe, w, h, a)

    r, run_s = run_timed(argv, a)
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    if a.dump:
        # Whose screen is being graded decides whose claims travel with it.
        # A dump of the panel's own network picker carrying the calculator's
        # plugin.json would have uicheck grading an OS screen against an app's
        # declared shape and minimum size, which is a category error in both
        # directions: TOUCH.md rule 14 is a question about a plugin, and the
        # OS is not one. It answers the same question honestly instead - these
        # screens run on every panel in the fleet, so the shape is `any` and
        # the minimum is the smallest board this project ships. Every other
        # rule, including rule 18's, applies unchanged. @req UI-10
        for path in write_dumps(ids[0], r.stdout, a.dump,
                                manifest=OS_MANIFEST if a.screen else None,
                                doc=a.screen):
            print(f"wrote {path}")
    if r.returncode == 6:
        print("the OS did not come back. That is a result, not a timeout: see "
              "the heap figures above, and plugin/host/README.md on what this "
              "tier can and cannot say about memory.")
    doubled = ", ".join(b["binding"] for b in bindings())
    print(f"tier 2b: build {build_s:.2f}s ({built} compiled), "
          f"run {run_s * 1000:.0f}ms, {w}x{h}, set {'+'.join(ids)}; "
          f"platform doubled: {doubled}")
    return r.returncode


# --------------------------------------------------------------------------
# housekeeping
# --------------------------------------------------------------------------

IDF_ERR = re.compile(r"#define\s+(ESP_ERR_[A-Z_]+)\s+(0x[0-9a-fA-F]+|-?\d+)")



def cmd_contract(a):
    """Run the capability contract against the doubles.

    The same cases are compiled into plugin/plugins/cap-contract and run on the
    device against the real capabilities. Neither run means much alone: what is
    being checked is that they agree.
    """
    t0 = time.time()
    srcs = [HOST / "contract" / "cap_contract.c",
            HOST / "contract" / "host_selftest.c",
            HOST / "contract" / "host_contract_main.c",
            HOST / "core" / "host_shim.c", HOST / "core" / "host_tasks.c",
            HOST / "core" / "host_console.c", HOST / "fakes" / "fake_reset.c", HEX_TEXT / "hex_text.c"]
    include_directories = [HOST / "shim", HOST / "core", HOST / "fakes", HOST / "contract", HEX_TEXT / "include", READING / "include"]
    caps, extra = [], []
    for d in sorted(CAPS.glob("*/capability.json")):
        c = json.loads(d.read_text())
        srcs += fake_for(c["component"])
        include_directories.append(d.parent / "include")
        caps.append(c["name"])
    flags = base_flags(include_directories) + ["-DCAP_CONTRACT_HOST=1", "-pthread"]
    units = [(s, f"contract__{s.stem}") for s in srcs]
    objs, built = compile_all(units, flags, BUILD / "contract", "contract")
    exe = BUILD / "contract" / "run"
    link(objs, exe, extra=["-pthread"] + extra)
    build_s = time.time() - t0
    argv = [str(exe)] + (["-v"] if a.verbose else [])
    r = subprocess.run(argv, capture_output=True, text=True)
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    print(f"  {len(caps)} capabilit(ies): {', '.join(caps)}; "
          f"build {build_s:.2f}s ({built} compiled)")
    return r.returncode


def report_os_seam():
    """PLG-30's line in `doctor`: does panel/main carry a host conditional?

    The list and the expression are plugin/host_seam.py's, and
    plugin/test/test_boundaries.py's check_os_seam() calls the same two
    functions - so this report and the check that fails the build cannot
    disagree about what the rule means. They did, in both halves, until #234:
    this read (".c", ".inc") against that one's (".c", ".h", ".inc"), and
    this tested for the substrings "ifdef HOST"/"ifndef HOST" against that
    one's regex, which also catches `#if defined(HOST)`. So a conditional
    written that way failed the build and was reported absent here, in the
    same run - a stronger claim resting on a weaker test.

    Lifted out of cmd_doctor() rather than left inline: it is the only part
    of that report with a rule behind it, and `doctor` was already at the
    length the ratchet holds it to.

    ONE list, iterated and counted: the number printed is len() of what was
    read, so a scan that narrows prints a smaller number instead of the same
    reassuring sentence.
    """
    os_srcs = host_seam.sources()
    guilty = host_seam.offenders(os_srcs)
    if guilty:
        print("  os sources    " + ", ".join(f.name for f in guilty)
              + " carry a host conditional. PLG-30 says the seam is board.h "
                "and the shim headers; a conditional in panel/main is a "
                "failure of that, not an implementation of it.")
        return 1
    print(f"  os sources    no host conditional in any of the "
          f"{len(os_srcs)} .c/.h/.inc sources in {rel(PANEL_MAIN)}")
    return 0


def m32_line():
    """Whether this machine can build the harness 32-bit, as one line.

    Tried rather than asserted: if the multilib is ever installed, building
    the harness -m32 removes the largest single difference between this and
    the board. Its own function because a backslash cannot appear inside an
    f-string expression before Python 3.12 - written inline, this line made
    the whole module unparseable on 3.11, so `import harness` failed and
    android/mkapk.py, which imports it, could not start at all.
    """
    probe = BUILD / "m32.c"
    BUILD.mkdir(parents=True, exist_ok=True)
    probe.write_text("#include <stdio.h>\nint main(void){return 0;}\n")
    r = subprocess.run([CC, "-m32", str(probe), "-o", str(BUILD / "m32")],
                       capture_output=True, text=True)
    if r.returncode != 0:
        return "not available here (no 32-bit libc); the harness is 64-bit"
    # Not "set HOSTCC='cc -m32'", which is what this line used to advise and
    # does not work: CC is used unsplit as argv[0] (compile_all(), link()), so
    # a HOSTCC with a flag in it is a FileNotFoundError on the next command.
    return "available — but nothing here can ask for it: $HOSTCC is argv[0], not a command line"


def dep_line(label, dep, cost):
    """A dependency's line in `doctor` - the whole report when it is missing.

    A present one names which candidate answered: the firmware's own copy and
    a hand-pointed checkout are not the same evidence.
    """
    if dep.found:
        return f"{label:<13} {rel(dep.found)} (present - {dep.where()})"
    return (f"{label:<13} MISSING - {cost}\n"
            + textwrap.indent(dep.report(72 - 14), " " * 14))


def cmd_doctor(a):
    bad = 0
    print(f"cc            {CC}: "
          f"{subprocess.run([CC, '--version'], capture_output=True, text=True).stdout.splitlines()[0]}")
    print(f"jobs          {JOBS}")
    print(dep_line("lvgl", LVGL_DEP, "tier 2 and 2b cannot run without it"))
    print(dep_line("cJSON", CJSON_DEP, "the scenario driver (host_scenario.c) cannot run without it"))

    # The one shim whose *values* have to agree with IDF rather than merely
    # compile. A plugin returning ESP_ERR_INVALID_SIZE and a test asserting
    # 0x104 have to be talking about the same number.
    real = IDF / "components" / "esp_common" / "include" / "esp_err.h"
    if real.exists():
        want = dict(IDF_ERR.findall(real.read_text()))
        mine = dict(IDF_ERR.findall((HOST / "shim" / "esp_err.h").read_text()))
        drift = [k for k in mine if k in want and int(mine[k], 0) != int(want[k], 0)]
        if drift:
            bad = 1
            print(f"esp_err       DRIFTED from IDF: {', '.join(sorted(drift))}")
        else:
            print(f"esp_err       {len(mine)} codes, values match {real}")
    else:
        print("esp_err       no IDF here to compare against")

    rc = subprocess.run([sys.executable, str(HOST / "lvconf.py"), "check"])
    bad |= 1 if rc.returncode else 0

    print(f"-m32          {m32_line()}")
    print(f"pointer       {8} bytes in this harness, 4 on every target in "
          f"plugin/targets.json. What that hides is in plugin/host/README.md.")

    # The OS tier. Which of panel/main's bindings are answered by a double,
    # and which of its own sources are replaced rather than compiled - the two
    # facts that decide what a green `harness.py os` is evidence about.
    try:
        binds = bindings()
    except Refused as e:
        print(f"os tier       REFUSED: {e}")
        return 1
    srcs = os_sources()
    print(f"os tier       panel/main + lumilang/engine: {len(srcs)} sources compiled unchanged "
          f"(from {(PANEL_MAIN / 'CMakeLists.txt').relative_to(ROOT)}), "
          f"{len(OS_REPLACED)} replaced ({', '.join(OS_REPLACED)})")
    for b in binds:
        real = b.get("uses_real") or []
        note = (f"; real: {', '.join(real)}" if real else "")
        print(f"  {b['binding']:<16} doubled by "
              f"{Path(b['double']).name}, {len(b['exposes'])} function(s), "
              f"mirrors {len(b['mirrors'])} IDF header(s){note}")
    missing = [b["double"] for b in binds
               if not (PLATFORM / b["double"]).exists()]
    if missing:
        bad = 1
        print(f"  MISSING       {', '.join(missing)}")
    return bad | report_os_seam()


def cmd_list(a):
    _, plugins, _ = plugc.load()
    print(f"{'plugin':<18} {'kind':<8} {'host tests':<12} capabilities")
    for pid, p in sorted(plugins.items()):
        tests = host_tests(pid)
        needs = ", ".join(sorted(r["cap"] for r in p.get("requires", []))) or "-"
        mark = ", ".join(t.name for t in tests) if tests else "none (PLG-20)"
        print(f"{pid:<18} {p['kind']:<8} {mark:<12} {needs}")
    return 0


def cmd_clean(a):
    if BUILD.exists():
        shutil.rmtree(BUILD)
    print(f"removed {rel(BUILD)}")
    return 0


def add_https_option(s):
    """Which cap_https this run uses: `fake` by
    default, so nothing already written against the scripted double changes
    meaning; `real` for libcurl over a real socket, only where a test means
    to reach a real server (a fixture-driven suite like plugin-manager's
    still wants `fake` - `real` has no fixtures and no rules programmed into
    it, so pointing it at a plugin's canned expectations proves nothing)."""
    s.add_argument("--https", choices=("fake", "real"), default="fake",
                   help="fake: the double, no request leaves this machine "
                        "(default). real: libcurl, over a real socket.")


def add_net_option(s):
    """Which cap_tcp (and, riding along, cap_wol) this run uses.

    `fake` is the default because every existing suite is written against the scripted
    model, `real` is the opt-in that opens an actual socket."""
    s.add_argument("--net", choices=("fake", "real"), default="fake",
                   help="fake: the double, no socket is opened (default). "
                        "real: plugin/host/real/real_cap_tcp.c, a real "
                        "socket. cap_wol composed alongside it also goes "
                        "real, unchanged.")


def add_keep_option(s):
    """Which cap_keep this run uses, `fake` by default as add_net_option()."""
    s.add_argument("--keep", choices=("fake", "real"), default="fake",
                   help="fake: the double, nothing survives this process "
                        "(default). real: plugin/host/real/real_cap_keep.c, "
                        "a real file under $CAP_KEEP_DIR or a fresh sandbox.")


def add_render_command(sub):
    """`render`'s options, in a function of their own so main() stays under the length gate."""
    s = sub.add_parser("render", help="tier 2: draw a plugin's view, headless (LUMILANG_RECORDS=1: the records-only "
                                      "engine, in a build of its own, UI-157)")
    s.add_argument("plugin")
    s.add_argument("--with", dest="with_", action="append", metavar="PLUGIN",
                   help="compose these into the set too, for a view that is "
                        "about what else is in the image (repeatable)")
    s.add_argument("--size", default="320x240",
                   help="one or more WxH, comma separated")
    s.add_argument("--dpi", type=int, default=150)
    s.add_argument("--shape", default="rect", choices=("rect", "round"),
                   help="what the panel is, which no framebuffer can say")
    s.add_argument("--nav", default="gesture",
                   choices=("gesture", "buttons", "edge"),
                   help="the device's navigation setting; buttons puts the "
                        "system bar on and insets every document by it")
    s.add_argument("--scale", type=float, default=1.0,
                   help="lumilang_set_scale(): text size steps, 0.5..2.0")
    s.add_argument("--density", type=int, default=1, choices=(1, 2),
                   help="device px per document px: the same layout, 2x the pixels")
    s.add_argument("--android-colour", action="store_true",
                   help="LVGL as the Android app builds it, 32 bits a pixel (APP-28)")
    s.add_argument("--ticks", type=int, default=2)
    # @req UI-9
    s.add_argument("--tick", type=int, default=1000,
                   help="take the picture at this ms on the LVGL clock, every "
                        "transition advanced to it; 1000 is settled (SPEC 9)")
    s.add_argument("--seed", type=int, default=1,
                   help="lumilang_set_seed(): the renderer's PRNG, for ambient motion")
    s.add_argument("--png", help="write PREFIX-WxH.png per geometry")
    s.add_argument("--dump", help="write PREFIX-WxH.json per geometry, in the "
                                  "format lumilang/TREEDUMP.md defines")
    s.add_argument("--state", metavar="FILE|JSON",
                   help="the state to render with: a path to a state file, "
                        "or the JSON itself")
    s.add_argument("--globals", metavar="FILE|JSON",
                   help="the host's globals (UI-89), each declared by the document or the plugin's view "
                        "and listed in lumilang-tools globals.json: {\"g.time.hour\": 0}")
    s.add_argument("--app", help="open this app id rather than the set's home")
    s.add_argument("--emit", action="append", help="a LumiLang verb, repeatable")
    s.add_argument("--doc", help="render this LumiLang document instead of the "
                                 "plugin's own view")
    s.add_argument("--scroll", action="append", metavar="ID=PX",
                   help="scroll a named container before the screenshot")
    s.add_argument("--again", action="store_true",
                   help="render the document a second time, as a timer "
                        "republish does, and report whether it rebuilt")
    s.add_argument("--again-state", dest="again_state", metavar="FILE|JSON",
                   help="... with this state the second time")
    s.add_argument("--again-doc", dest="again_doc", metavar="FILE",
                   help="render a different document second, so the "
                        "answer to \"what is on the glass when a "
                        "render is refused\" can be read off the tree "
                        "dump. A refusal is reported and the run "
                        "continues (CAP-1, DEV-9)")
    s.add_argument("--no-tree", action="store_true")
    s.add_argument("--lumilangdump", action="store_true",
                   help="link tools/lumilangdump: the tree gains UI-65's internal judgements")
    add_theme_options(s)
    s.set_defaults(fn=cmd_render)


def parser():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    sub = ap.add_subparsers(required=True)

    sub.add_parser("doctor", help="is this machine able to run the harness?").set_defaults(fn=cmd_doctor)
    sub.add_parser("list", help="plugins, and which carry a host test").set_defaults(fn=cmd_list)
    sub.add_parser("clean", help="remove plugin/host/build").set_defaults(fn=cmd_clean)
    sub.add_parser("lvgl", help="build host LVGL and stop").set_defaults(fn=lambda a: (build_lvgl(), 0)[1])

    s = sub.add_parser("contract", help="check the doubles refuse where the "
                                       "real capabilities refuse")
    s.add_argument("-v", "--verbose", action="store_true")
    s.set_defaults(fn=cmd_contract)

    s = sub.add_parser("test", help="tier 1: a plugin's logic, on this machine")
    s.add_argument("plugins", nargs="*")
    s.add_argument("--with", dest="with_", action="append", metavar="PLUGIN",
                   help="compose these into the set too, for a test that is "
                        "about what else is in the image (repeatable). Only "
                        "with one plugin named, because a set is a set")
    add_https_option(s)
    add_net_option(s)
    add_keep_option(s)
    s.set_defaults(fn=cmd_test)

    add_render_command(sub)

    s = sub.add_parser("os", help="tier 2b: boot panel/main on this machine")
    add_os_options(s)
    add_theme_options(s)
    s.set_defaults(fn=cmd_os)
    return ap


def main():
    a = parser().parse_args()
    try:
        return a.fn(a)
    except plugc.Refused as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2
    except Refused as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
