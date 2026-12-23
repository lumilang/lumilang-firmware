#!/usr/bin/env python3
"""lvbase - one stored measurement baseline per integration head of the lv_obj removal, and a head measured against it.

    lvbase.py make SHA [--store DIR] [--screens DIR] [--parts LIST] [--jobs 2]
    lvbase.py compare SHA TREE [--store DIR] [--only DOCS] [--image] [--parts LIST] [--jobs 2]
    lvbase.py send SHA LAB --store DIR       copy a stored baseline into a lab's store (orchestrator side)
    lvbase.py fetch SHA LAB --store DIR      copy a lab's baseline out; the store keeps the three newest

`make` (in a lab) builds a worktree at SHA once and stores STORE/SHA12/: chips.json (lumilang.c.obj text/data/bss and md5
compiled alone, and the linked panel image's sections, esp32c3-4mb and esp32s3-4mb, ccache off, each chip's lumilang.c
compile command read from its compile_commands.json); band.json (EMPTY, every sixth corpus document, and SWAPPED_DOCUMENTS
again on a byte-swapped panel, rows named `<document>#rgb565-swapped`; callgrind Ir
inclusive of ph_build/ph_draw/ph_patch/ph_settle [host, 480x480], run twice); screens.json (the compared screens of
--screens: Ir and RAM after build [wasm32, 480x480], run twice); ram.json (LumiLang heap + LVGL pool after build of every
corpus document [wasm32, 480x480]); corpus.json.gz (every corpus document's picture hash and dump rows [host harness,
480x480 and 320x240]); manifest.json (tool version, toolchains, flags, minutes per stage, and the host build's lab state:
its tree's path, a hash of each file its compiles read outside the tree, and MEASURED, the one environment every
measured binary runs in, whatever the caller's holds: its size moves Ir as a path's length does). A run where any build or row
failed, or whose two runs disagree on a row's outcome, stores nothing and exits 1.

`compare` builds only TREE (a directory, or a ref checked out as a worktree) with its own flags and prints flash per
chip against the 256 B gate, every band row slower than base, the screens, RAM and every document whose picture or dump
differs; it refuses when the head's host build ran in another lab state than the base's (a tree path of another length, or
a file read outside the tree that differs, or another MEASURED), as a worktree of a ref at the base's path does not. `--only DOCS` (a file of paths, or a comma list of path parts) limits the band, RAM and corpus to those
documents; `--image` also links both chips' images; esp32s3-4mb is built only when esp32c3-4mb rose by more than 128 B, or
with `--both-chips`; `--parts` picks of chips,band,screens,ram,corpus.
Every row (a chip's build, the host build, a band run, a screen, a document's RAM, a document's picture at one size, a patch
pick) is looked up in tools/benchcache.py's store first and printed `from the cache: ...` when it hits; `--no-cache` measures
every row fresh and stores nothing.
@req MEA-9 @req MEA-21
"""
import argparse
import concurrent.futures
import datetime
import functools
import gzip
import hashlib
import importlib.util
import inspect
import io
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
from collections.abc import Mapping
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchcache  # noqa: E402
import benchnode  # noqa: E402

VERSION = 1
PARTS = ("chips", "band", "screens", "ram", "corpus")
CHIPS = ("esp32c3-4mb", "esp32s3-4mb")
SET = ("launcher", "lumilang-remote", "mqtt-link")
PHASES = ("build", "draw", "patch", "settle")
SIZES = ("480x480", "320x240")
CONTROLS = ("thermostat", "turntable_house_v2", "sonos_mixer")
SWAPPED = "#rgb565-swapped"   # a band row drawn on a byte-swapped panel (HW-193): its own fills, mixes and spans
SWAPPED_DOCUMENTS = CONTROLS + ("parking_tennis", "stone-marble", "composites", "parking_chart")
GATE_BYTES = 256
LEAN_RISE = 128
STATE_DIRECTORIES = ("lumilang/render_harness/build", "plugin/host/build", "tools/wasmsim/build")
FREE_FLOOR = 5 << 30
KEEP_HEADS = 3
EMPTY_DOCUMENT = '{"lumilang":1,"id":"empty","root":{"type":"col","width":"fill","height":"fill"}}'
COMMON = ["--dpi", "150", "--partial", "--band-lines", "51", "--no-tree"]
SECRET_DEFINE = re.compile(r"PASS|SECRET|TOKEN|CRED|KEY", re.I)
CREDENTIAL_ENVIRONMENT = ("PANEL_MQTT_", "MQTT_LINK_", "MQTT_USERNAME", "MQTT_PASSWORD")
ENVIRONMENT = {name: value for name, value in os.environ.items() if not name.startswith(CREDENTIAL_ENVIRONMENT)}
ENVIRONMENT.update(LUMILANG_THEME="lumen-dark", HOST_JOBS="2", MAKEFLAGS="-j2", CMAKE_BUILD_PARALLEL_LEVEL="2",
                   IDF_CCACHE_ENABLE="0", CCACHE_DISABLE="1")

# The whole environment of a measured run, alike in every lab; the engine's TREE_TRACE and TREE_STATES stay out.
MEASURED = {"PATH": "/usr/bin:/bin", "LC_ALL": "C"}
# A store made outside MEASURED is refused: integration's stores are made inside it since batch 23.
MEASURED_REQUIRED = True


# The store rows are looked up in; main() turns it on, a library caller measures fresh.
CACHE = benchcache.Cache("lvbase", enabled=False, quiet=True)
SCRIPTS = (Path(__file__).resolve(),)


class Refused(Exception):
    """A baseline that must not be stored, or a comparison that cannot be made."""


def run(command, directory, timeout=3600, environment=None):
    """A command under nice, its output captured and its CPU seconds metered."""
    return benchcache.run(["nice", "-n", "10", *command], directory, environment or ENVIRONMENT, timeout)


def tool_inputs(**inputs):
    """The inputs every row of these tools shares: the scripts that read its figures, and the store's own version."""
    return dict(inputs, scripts=benchcache.tool_digest(*SCRIPTS))


@functools.lru_cache(maxsize=None)
def valgrind_version():
    """valgrind's version and the digest of its own files (the callgrind tool, its preloads, callgrind_annotate)."""
    return [benchcache.command_version(["valgrind", "--version"]), benchcache.valgrind_files()]


def git(tree, *words):
    return subprocess.run(["git", "-C", str(tree), *words], capture_output=True, text=True, check=True).stdout.strip()


def require_room(path):
    free = shutil.disk_usage(path).free
    if free < FREE_FLOOR:
        raise Refused(f"{free >> 20} MB free at {path}, under the 5 GB floor for a build tree")


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def load_module(tree, name):
    """TREE's own tools/NAME.py, so a tree's documents are listed and lowered by that tree."""
    specification = importlib.util.spec_from_file_location(f"{name}_{abs(hash(str(tree)))}", Path(tree) / "tools" / f"{name}.py")
    module = importlib.util.module_from_spec(specification)
    specification.loader.exec_module(module)
    return module


# ---------------------------------------------------------------- building

def install_packages(tree):
    """The LumiLang tools' packages libdoc lowers a `use` with (package.json: lumilang-tools first), when the tree has none."""
    if (tree / "node_modules" / ".bin" / "lumilanglib").exists():
        return
    for command in (["npm", "ci", "--prefix", "lumilang-tools", "--no-audit", "--no-fund"], ["npm", "ci", "--no-audit", "--no-fund"]):
        installed = run(command, tree, timeout=900)
        if installed.returncode:
            raise Refused(f"{' '.join(command)} failed: {installed.stderr[-300:]}")


def host_compiler(tree):
    """A cc that writes TREE as `.` and either LVGL copy as `lvgl` into __FILE__: a path's length moves Ir through .rodata."""
    lvgl = [tree / "panel/managed_components/lvgl__lvgl"] + ([Path(ENVIRONMENT["LVGL_DIR"])] if ENVIRONMENT.get("LVGL_DIR") else [])
    maps = [f"-ffile-prefix-map={path}=." for path in dict.fromkeys((str(tree), str(tree.resolve())))]
    maps += [f"-ffile-prefix-map={path}=lvgl" for path in dict.fromkeys(str(copy) for path in lvgl for copy in (path, path.resolve()))]
    wrapper = tree / ".tmp" / "lvbase-cc"
    wrapper.parent.mkdir(parents=True, exist_ok=True)
    wrapper.write_text(f'#!/bin/sh\nexec {shlex.quote(ENVIRONMENT.get("HOSTCC", "cc"))} {" ".join(map(shlex.quote, maps))} "$@"\n')
    wrapper.chmod(0o755)
    return dict(ENVIRONMENT, HOSTCC=str(wrapper))


def carries_path(binary, tree):
    return any(f"{path}/".encode() in binary.read_bytes() for path in (tree, tree.resolve()))


def native_for_compiler(tree, environment):
    """(the native renderer, the file naming the compiler map it was built by, that map's text); a build by another map goes."""
    native = tree / "tools/wasmsim/build/native/render"
    compiler = Path(environment["HOSTCC"]).read_text()
    built_by = native.parent / "lvbase-cc"
    if not built_by.is_file() or built_by.read_text() != compiler:
        shutil.rmtree(native.parent, ignore_errors=True)
    return native, built_by, compiler


def build_host(tree, traced=None):
    """The tree's render harness, native host_render and render.wasm with its runner, each by the tree's own build (TRACED: the
    environment additions of a traced build)."""
    install_packages(tree)
    environment = dict(host_compiler(tree), **(traced or {}))
    built = run([sys.executable, "lumilang/render_harness/build.py"], tree, environment=environment)
    if built.returncode:
        raise Refused(f"render harness build failed: {built.stdout[-300:]}{built.stderr[-300:]}")
    native, built_by, compiler = native_for_compiler(tree, environment)
    script = ("import sys; sys.path.insert(0, 'tools/wasmsim'); import wasmsim, metercal; "
              "wasmsim.build_runner(); wasmsim.build_module(); metercal.build_native()")
    built = run([sys.executable, "-c", script], tree, environment=environment)
    if built.returncode:
        raise Refused(f"wasm and native build failed: {built.stdout[-300:]}{built.stderr[-300:]}")
    if carries_path(native, tree):
        raise Refused(f"{native} still names {tree}: its Ir would not compare with another tree's")
    built_by.write_text(compiler)
    binaries = host_paths(tree)
    missing = [name for name, path in binaries.items() if not path.is_file()]
    if missing:
        raise Refused(f"the host build left no {', '.join(missing)}")
    return binaries


def host_paths(tree):
    return {"harness": tree / "lumilang/render_harness/build/render_harness", "native": tree / "tools/wasmsim/build/native/render",
            "wasm": tree / "tools/wasmsim/build/render.wasm", "runner": tree / "tools/wasmsim/build/wasmrun"}


class HostBuild(Mapping):
    """build_host's binaries, known by digest from the store when it holds this tree's build: the build runs only when a row
    misses and needs a binary, and must then give the stored digests."""

    def __init__(self, tree):
        self.tree, self.paths, self.built = tree, host_paths(tree), False
        if not CACHE.enabled:
            build_host(tree)
            self.built, self.figures, self.state = True, None, build_state(tree)
            return

        def measure(traced):
            # only a build from empty build directories is stored: an incremental one may keep objects of other flags
            fresh = not any((tree / directory).exists() and any((tree / directory).iterdir()) for directory in STATE_DIRECTORIES)
            build_host(tree, traced)
            self.built = True
            return {"status": "ok" if fresh else "incremental", "state": build_state(tree),
                    "digests": {name: benchcache.file_digest(path) for name, path in self.paths.items()},
                    "libraries": {name: sorted(benchcache.libraries(path)) for name, path in self.paths.items()}}
        self.inputs = tool_inputs(compiler=benchcache.command_version(["cc", "--version"]),
                                  environment=benchcache.environment_digest(host_compiler(tree)))
        self.figures = CACHE.measured("host-build", "host build", self.inputs, measure, tree=tree, pin_tree=True)
        self.state = self.figures["state"]

    def digest(self, name):
        return self.figures["digests"][name] if self.figures else benchcache.file_digest(self.paths[name])

    def library_paths(self, name):
        return self.figures["libraries"][name] if self.figures else sorted(benchcache.libraries(self.paths[name]))

    def __getitem__(self, name):
        if not self.built:
            build_host(self.tree)
            self.built = True
            digests = {key: benchcache.file_digest(path) for key, path in self.paths.items()}
            if digests != self.figures["digests"]:
                family = CACHE.family_key("host-build", CACHE.full_inputs(self.inputs, self.tree, pin_tree=True))
                CACHE.alarm(family, "host build", CACHE.lookup(family, self.tree) or {"made": "?", "lab": "?"}, {"digests": digests})
                raise Refused("the host build's binaries differ from the digests the store held for this tree: "
                              "the build key misses an input; measure again with --no-cache")
        return self.paths[name]

    def __iter__(self):
        return iter(self.paths)

    def __len__(self):
        return len(self.paths)


def build_state(tree):
    """The lab state a host build ran in: its tree's path, whose length moves Ir, and a hash of every file its compiles
    read outside the tree and /usr (the LVGL and cJSON mounts, the fetchdep caches), as the build's .d files name them."""
    root = tree.resolve()
    read = set()
    for directory in STATE_DIRECTORIES:
        for depend in (root / directory).rglob("*.d"):
            read.update(os.path.realpath(word) for word in depend.read_text(errors="replace").split()
                        if word.startswith("/") and not word.endswith(":"))
    outside = [path for path in sorted(read) if not path.startswith((f"{root}/", "/usr/")) and os.path.isfile(path)]
    return {"tree": str(root), "files": {path: hashlib.sha256(Path(path).read_bytes()).hexdigest()[:16] for path in outside},
            "environment": MEASURED}


def check_state(base, head):
    """Refuse a comparison of two builds made in different lab states, naming what differs."""
    if not base:
        print("lvbase compare: the base names no build state (made before lvbase recorded one): its rows may be stale")
        return
    why = []
    if "environment" not in base and MEASURED_REQUIRED:
        why.append("the base's rows were measured in its caller's environment, not in MEASURED: make the store again")
    elif "environment" not in base:
        print("lvbase compare: the base names no measured environment (made before lvbase ran its binaries in MEASURED): "
              "its rows may differ by what the size of its caller's environment moved")
    elif base["environment"] != head["environment"]:
        why.append(f"the base was measured in the environment {base['environment']} and the head in {head['environment']}")
    if len(base["tree"]) != len(head["tree"]):
        why.append(f"the base was built at {base['tree']} ({len(base['tree'])} characters) and the head at {head['tree']} "
                   f"({len(head['tree'])}): a path's length moves Ir; compare a ref, which builds where the base was built")
    differing = sorted(path for path in base["files"].keys() | head["files"].keys() if base["files"].get(path) != head["files"].get(path))
    if differing:
        why.append(f"{len(differing)} files the builds read outside their trees differ: {', '.join(differing[:8])}")
    if why:
        raise Refused("the two arms were built in different lab states: " + "; ".join(why))


def compile_flags(command, tree):
    """The defines and code options of one compile command, the tree's path written <tree>; include paths, files and
    secret-looking defines left out."""
    words = [word.replace(str(tree), "<tree>") for word in shlex.split(command)]
    kept = [word for word in words[1:] if word.startswith(("-D", "-f", "-m", "-O", "-std", "-g"))]
    return [word for word in kept if not (word.startswith("-D") and SECRET_DEFINE.search(word.split("=")[0]))]


def object_sizes(size_tool, path):
    """text, data, bss of one object, as binutils size prints them."""
    lines = run([size_tool, str(path)], path.parent).stdout.splitlines()
    text, data, bss = (int(field) for field in lines[-1].split()[:3])
    return {"text": text, "data": data, "bss": bss}


def object_digest(strip_tool, path):
    """md5 of the object without its debug sections, which carry the tree's path."""
    stripped = path.with_suffix(".stripped")
    run([strip_tool, "--strip-debug", str(path), str(stripped)], path.parent)
    digest = hashlib.md5(stripped.read_bytes()).hexdigest()
    stripped.unlink()
    return digest


def section_sizes(size_tool, path):
    """Every allocated section of a linked image with its size, from size -A."""
    sections = {}
    for line in run([size_tool, "-A", str(path)], path.parent).stdout.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[0].startswith(".") and fields[1].isdigit() and not fields[0].startswith(".debug"):
            sections[fields[0]] = int(fields[1])
    return sections


def build_chip(tree, chip, image):
    """One chip's figures, from the store when it holds this tree's build of them, with the minutes the build took (0: a hit)."""
    started = time.time()
    environment = dict(ENVIRONMENT, **({} if image else {"PLUGC_LUMILANG_OBJECTS": "1"}))
    inputs = tool_inputs(chip=chip, image=image, set=list(SET), environment=benchcache.environment_digest(environment))
    result = CACHE.measured("chip-build", f"{chip} build", inputs, lambda traced: chip_figures(tree, chip, image, dict(environment, **traced)),
                            tree=tree, pin_tree=True)
    return dict(result, minutes=round((time.time() - started) / 60, 1))


def chip_figures(tree, chip, image, environment):
    """One chip's set configured afresh (a set keeps the environment it was configured in); lumilang.c.obj alone unless image."""
    set_directory = tree / "panel" / "sets" / chip / "lvbase"
    shutil.rmtree(set_directory, ignore_errors=True)
    built = run([sys.executable, "plugin/plugc.py", "--target", chip, "build", *SET, "--name", "lvbase"], tree, environment=environment)
    if built.returncode:
        raise Refused(f"{chip} build failed: {built.stdout[-400:]}{built.stderr[-300:]}")
    commands = next(set_directory.rglob("compile_commands.json"), None)
    lumilang_object = next(set_directory.rglob("lumilang.c.obj"), None)
    if not commands or not lumilang_object:
        raise Refused(f"{chip} build left no compile_commands.json or lumilang.c.obj under {set_directory}")
    entry = next((entry for entry in json.loads(commands.read_text()) if entry["file"].endswith("lumilang/engine/lumilang.c")), None)
    if not entry:
        raise Refused(f"{chip}: lumilang/engine/lumilang.c is not in {commands}")
    command = entry.get("command") or " ".join(shlex.quote(word) for word in entry["arguments"])
    compiler = shlex.split(command)[0]
    size_tool = re.sub(r"gcc$", "size", compiler)
    result = {"lumilang_object": object_sizes(size_tool, lumilang_object),
              "lumilang_object_md5": object_digest(re.sub(r"gcc$", "objcopy", compiler), lumilang_object),
              "flags": compile_flags(command, tree), "compiler": run([compiler, "--version"], tree).stdout.splitlines()[0], "status": "ok"}
    if image:
        elf = next((path for path in set_directory.rglob("*.elf") if "bootloader" not in str(path)), None)
        if not elf:
            raise Refused(f"{chip} image build left no .elf under {set_directory}")
        result["image"] = section_sizes(size_tool, elf)
    shutil.rmtree(set_directory, ignore_errors=True)
    return result


# ---------------------------------------------------------------- measuring

def lowered(tree, source, key):
    """The text a panel is sent for SOURCE (its `use` inlined by the tree's libdoc; None: the empty page), as a path
    relative to TREE that is alike in every tree: a path's length moves callgrind's Ir."""
    text = EMPTY_DOCUMENT if source is None else tree_lowering(tree).resolved_text(source)
    if source is not None and source.is_relative_to(tree) and text == source.read_text():
        return source.relative_to(tree)
    relative = Path(".tmp") / "lvbase-docs" / key.replace("/", "__")
    target = tree / relative
    target.parent.mkdir(parents=True, exist_ok=True)
    if not target.is_file() or target.read_text() != text:
        # by rename: a band row of the same document on another thread may be reading the file now
        scratch = target.with_name(f".{target.name}.{os.getpid()}.{threading.get_ident()}")
        scratch.write_text(text)
        os.replace(scratch, target)
    return relative


@functools.lru_cache(maxsize=None)
def corpus_document(tree, name):
    return lowered(tree, None if name == "EMPTY" else tree / name, "empty.lumi.json" if name == "EMPTY" else name)


LOWERING_LOCK = threading.Lock()


@functools.lru_cache(maxsize=None)
def tree_lowering(tree):
    """TREE's lumilang/libdoc.py, loaded once (threads share it)."""
    with LOWERING_LOCK:
        sys.path.insert(0, str(tree / "lumilang"))
        try:
            specification = importlib.util.spec_from_file_location(f"libdoc_{abs(hash(str(tree)))}", tree / "lumilang" / "libdoc.py")
            module = importlib.util.module_from_spec(specification)
            specification.loader.exec_module(module)
            return module
        finally:
            sys.path.pop(0)


def state_text(tree, name):
    path = (tree / name).with_name(Path(name).name.replace(".lumi.json", ".state.json"))
    return path.read_text() if name != "EMPTY" and path.is_file() else None


def changed_value(value):
    if isinstance(value, bool):
        return not value
    if isinstance(value, int):
        return 1 - value if value in (0, 1) else value + max(1, abs(value) // 10)
    return round(value + max(1.0, abs(value) * 0.1), 2)


def phases_line(output):
    for line in output.splitlines():
        if line.startswith("@@PHASES "):
            try:
                return json.loads(line[9:])
            except ValueError:
                return None
    return None


def pick_patch(tree, binaries, name):
    """The first scalar state key whose change draws pixels: the band's patch for this document, stored with the band."""
    document = corpus_document(tree, name)
    def inputs():
        return tool_inputs(binary=benchcache.binary_digest(binaries, "native"), document=str(document), state=state_text(tree, name),
                           environment=benchcache.environment_digest(ENVIRONMENT), platform=benchcache.platform_digest(binaries, "native"))
    figures = CACHE.measured("patch-pick", f"{name} patch", inputs, lambda traced: {"status": "ok", "patch": first_drawing_patch(tree, binaries, name, traced)},
                             tree=tree, declared=[binary_paths(binaries)["native"]],
                             keep=lambda figures: figures["patch"] is not None)
    return figures["patch"]


def first_drawing_patch(tree, binaries, name, traced):
    try:
        state = json.loads(state_text(tree, name) or "null")
    except ValueError:
        return None
    if not isinstance(state, dict):
        return None
    document = corpus_document(tree, name)
    for key, value in state.items():
        if value is None or isinstance(value, (list, dict, str)):
            continue
        after = json.dumps(dict(state, **{key: changed_value(value)}))
        ran = run([str(binaries["native"].relative_to(tree)), "--size", "480x480", *COMMON, "--state", json.dumps(state), "--again-state", after,
                   "--doc", str(document), "--phases", "1"], tree, timeout=300, environment=dict(ENVIRONMENT, **traced))
        found = phases_line(ran.stdout + ran.stderr)
        if found and found.get("settle", {}).get("px", 0) > 0:
            return [key, after]
    return None


def inclusive_ir(annotated, symbol):
    found = re.search(rf"^\s*([\d,]+) \([^)]*\)\s+\S*:ph_{symbol}\b", annotated, re.M)
    return int(found.group(1).replace(",", "")) if found else None


def binary_paths(binaries):
    """The binaries' paths without building them: a lazy build's, else the mapping itself."""
    return binaries.paths if hasattr(binaries, "paths") else binaries


def callgrind_row(tree, binaries, document, state, again, scratch, extra=()):
    """Inclusive Ir of the four phases of one render (`extra` its further arguments); status ok only when the render reported ok."""
    command = [str(binary_paths(binaries)["native"].relative_to(tree)), "--size", "480x480", *COMMON, *extra]
    if state is not None:
        command += ["--state", state]
    if again:
        command += ["--again-state", again]
    command += ["--doc", str(document), "--phases", "1"]
    def inputs():
        return tool_inputs(binary=benchcache.binary_digest(binaries, "native"), command=command, environment=MEASURED,
                           platform=benchcache.platform_digest(binaries, "native"), valgrind=valgrind_version(), tier="host callgrind")
    return CACHE.measured("callgrind-row", f"{document}{' ' + ' '.join(extra) if extra else ''} band row", inputs,
                          lambda _: callgrind_run(tree, binaries, command, scratch), tree=tree, declared=[binary_paths(binaries)["native"]],
                          traced=lambda traced: run(command, tree, timeout=300, environment=dict(MEASURED, **traced)))


def callgrind_run(tree, binaries, command, scratch):
    binaries["native"]   # a lazy build runs now
    with tempfile.TemporaryDirectory(dir=scratch) as directory:   # one directory a run: no stale output of an earlier one
        output = Path(directory) / "callgrind.out"
        try:
            ran = run(["valgrind", "--tool=callgrind", f"--callgrind-out-file={output}", *command], tree, timeout=1800, environment=MEASURED)
        except subprocess.TimeoutExpired:
            return {"status": "timeout"}
        reported = phases_line(ran.stdout + ran.stderr)
        annotated = benchcache.run(["callgrind_annotate", "--inclusive=yes", "--threshold=100", str(output)], None, ENVIRONMENT)
    if annotated.returncode:
        return {"status": f"callgrind_annotate {annotated.returncode}"}
    row = {phase: inclusive_ir(annotated.stdout, phase) for phase in PHASES}
    row["status"] = "ok" if reported and reported.get("ok") and row["build"] and row["draw"] else outcome(ran, reported)
    row["theme"] = theme_place(reported or {})
    return row


def theme_place(row):
    """Where a row's render derived its theme: `boot`, before every measured phase, or `build`, inside it (a harness older than `"theme"`)."""
    return row.get("theme", "build")


def refuse_across_theme(pairs):
    """Refuse (name, base row, head row) pairs measured with the theme derivation in different places: the build moves by a derivation."""
    differ = [name for name, base, head in pairs
              if base.get("status") == "ok" and head.get("status") == "ok" and theme_place(base) != theme_place(head)]
    if differ:
        raise Refused(f"{len(differ)} rows (first {differ[0]}) derive the theme in the build on one side and at boot on the other, "
                      "so every build differs by one derivation: compare against a base whose harness derives at boot")


def outcome(ran, reported):
    """A render that drew nothing: `refused` when the engine refused the document (an outcome, stored), else a failure."""
    refused = (reported or {}).get("err") or "document refused" in ran.stderr or "@@RECORDS" in ran.stderr
    return "refused" if refused else f"fail {ran.returncode}"


def parallel(function, items, jobs):
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        return list(pool.map(function, items))


def band_documents(documents):
    """The band sample (EMPTY, every sixth corpus document and the three controls), and the other documents."""
    sample = ["EMPTY"] + [name for position, name in enumerate(documents)
                          if position % 6 == 0 or Path(name).name in {f"{control}.lumi.json" for control in CONTROLS}]
    return sample, [name for name in documents if name not in sample]


def selected(name, only):
    return not only or name == "EMPTY" or any(part in name for part in only)


def measure_band(tree, binaries, documents, patches, runs, jobs, scratch):
    """Per document, `runs` callgrind rows of the four phases; a SWAPPED row draws its document on a byte-swapped panel."""
    def one(row):
        name = row.removesuffix(SWAPPED)
        extra = ("--color", "rgb565-swapped") if row != name else ()
        patch = patches.get(name)
        document = corpus_document(tree, name)
        state = state_text(tree, name)
        state = json.dumps(json.loads(state)) if state else None
        return [callgrind_row(tree, binaries, document, state, patch[1] if patch else None, scratch, extra) for _ in range(runs)]
    return dict(zip(documents, parallel(one, documents, jobs)))


def wasm_ram(tree, binaries, document, state, again):
    """LumiLang heap and LVGL pool after build and after the first draw, and the peak, from render.wasm's phases [wasm32]."""
    paths = binary_paths(binaries)
    document = tree / document
    command = [str(paths["runner"]), "--dir", str(tree), "--dir", str(document.parent), "--", str(paths["wasm"]),
               "--size", "480x480", *COMMON, "--doc", str(document), "--phases", "1"]
    if state is not None:
        command[-4:-4] = ["--state", state] + (["--again-state", again] if again else [])
    def inputs():
        return tool_inputs(runner=benchcache.binary_digest(binaries, "runner"), wasm=benchcache.binary_digest(binaries, "wasm"),
                           command=[word.replace(str(tree), "<tree>") for word in command], environment=MEASURED, platform=benchcache.platform_digest(binaries, "runner"), tier="wasm32")
    return CACHE.measured("wasm-ram", f"{document.relative_to(tree) if document.is_relative_to(tree) else document} RAM", inputs,
                          lambda traced: wasm_run(binaries, command, tree, traced), tree=tree, declared=[paths["runner"], paths["wasm"]])


def wasm_run(binaries, command, tree, traced):
    binaries["wasm"]   # a lazy build runs now
    try:
        ran = run(command, tree, timeout=600, environment=dict(MEASURED, **traced))
    except subprocess.TimeoutExpired:
        return {"status": "timeout"}
    boot = next((json.loads(line[6:])["used"] for line in ran.stdout.splitlines() if line.startswith("@@MEM ")), None)
    reported = phases_line(ran.stdout) or {}
    if boot is None or not isinstance(reported.get("build"), dict) or not isinstance(reported.get("draw"), dict):
        return {"status": outcome(ran, reported)}
    return dict(ram_figures(reported, boot), status="ok")


def ram_figures(reported, boot):
    """LVGL pool (less what boot held) plus LumiLang heap, after build, after the first draw, and the peak of every phase."""
    build, draw = reported["build"], reported["draw"]
    phases = [value for value in reported.values() if isinstance(value, dict)]
    return {"after_build": build["pool_used"] - boot + (build.get("heap_live") or 0),
            "after_draw": draw["pool_used"] - boot + (draw.get("heap_live") or 0),
            "peak": max(value.get("pool_max", 0) for value in phases) - boot + max(value.get("heap_peak", 0) for value in phases)}


def measure_screens(tree, binaries, screens, runs, scratch):
    """Each compared screen: `runs` callgrind rows at its base state with its step as the patch, and its RAM [wasm32]."""
    rows = {}
    for source in sorted(screens.glob("*.lumi.json")):
        name = source.name[:-len(".lumi.json")]
        document = lowered(tree, source, f"screen-{name}.lumi.json")
        base, step = (json.dumps(json.loads((screens / f"{name}.{kind}.json").read_text())) for kind in ("base", "step"))
        rows[name] = {"runs": [callgrind_row(tree, binaries, document, base, step, scratch) for _ in range(runs)],
                      "ram": wasm_ram(tree, binaries, document, base, step)}
    return rows


def measure_ram(tree, binaries, documents, jobs):
    def one(name):
        state = state_text(tree, name)
        return wasm_ram(tree, binaries, corpus_document(tree, name), json.dumps(json.loads(state)) if state else None, None)
    return dict(zip(documents, parallel(one, documents, jobs)))


def picture_hash(path):
    from PIL import Image
    with Image.open(path) as picture:
        rgb = picture.convert("RGB")
        return f"{rgb.size[0]}x{rgb.size[1]}:" + hashlib.sha256(rgb.tobytes()).hexdigest()


def measure_corpus(tree, binaries, documents, jobs, scratch, keep=None):
    """Every document at both sizes by the tree's corpus_parity.render: picture hash, dump rows, error, refusal."""
    parity = load_module(tree, "corpus_parity")
    parity.subprocess = benchcache.MeteredSubprocess()
    directory = scratch / "corpus"
    directory.mkdir(parents=True, exist_ok=True)
    parity_script = benchcache.file_digest(tree / "tools" / "corpus_parity.py") if (tree / "tools" / "corpus_parity.py").is_file() else None

    def render(name, size, stem):
        sent = [tree / corpus_document(tree, name)] if "document" in inspect.signature(parity.render).parameters else []   # #4805: resolved by the caller
        picture, rows, error, refused = parity.render(tree, binaries["harness"], name, *sent, size, "rect", str(stem))
        case = {"error": error, "refused": refused, "rows": rows,
                "pixels": picture_hash(picture) if picture.is_file() and not error else None}
        if keep and picture.is_file():
            shutil.copy2(picture, Path(keep) / picture.name)
        picture.unlink(missing_ok=True)
        return dict(case, status="ok" if not error else "error")

    def one(job):
        name, size = job
        stem = directory / (name.replace("/", "__").replace(".lumi.json", "") + "@" + size)
        if keep:
            return render(name, size, stem)
        def inputs():
            return tool_inputs(harness=benchcache.binary_digest(binaries, "harness"), name=name, size=size, shape="rect",
                               document=benchcache.file_digest(tree / corpus_document(tree, name)), parity=parity_script,
                               environment=benchcache.environment_digest(os.environ), platform=benchcache.platform_digest(binaries, "harness"))
        paths = binary_paths(binaries)
        case = CACHE.measured("corpus-picture", f"{name}@{size} picture", inputs, lambda _: render(name, size, stem), tree=tree,
                              declared=[paths["harness"], Path(f"{stem}.d") / Path(name).name])
        return {key: value for key, value in case.items() if key != "status"}
    jobs_list = [(name, size) for size in SIZES for name in documents]
    return {f"{name}@{size}": case for (name, size), case in zip(jobs_list, parallel(one, jobs_list, jobs))}


# ---------------------------------------------------------------- refusing

def failed_band(rows):
    failures = []
    for name, runs in rows.items():
        statuses = sorted({run_row["status"] for run_row in runs})
        bad = [f"band {name}: {status}" for status in statuses if status not in ("ok", "refused")]
        if not bad and (len(statuses) > 1 or len({tuple(run_row.get(phase) is None for phase in PHASES) for run_row in runs}) > 1):
            bad = [f"band {name}: the runs disagree ({', '.join(statuses)}, or on which phases ran)"]
        failures += bad
    return failures


def failed_screens(rows):
    return [f"screen {name}: {run_row['status']}" for name, row in rows.items() for run_row in row["runs"] + [row["ram"]]
            if run_row["status"] != "ok"]


def failed_ram(rows):
    return [f"ram {name}: {row['status']}" for name, row in rows.items() if row["status"] not in ("ok", "refused")]


def failed_corpus(rows):
    """A crash, a timeout or a render with no dump rows; a refusal or a document the harness rejects is an outcome."""
    return [f"corpus {key}: {case['error'][:120]}" for key, case in rows.items()
            if case["error"] and (case["error"] in ("timeout", "no dump rows") or case["error"].startswith("exit -"))]


def failed_rows(part, rows):
    """The rows of one stored part that failed, as `part key: why`: the store's refusal list."""
    return {"band": failed_band, "screens": failed_screens, "ram": failed_ram, "corpus": failed_corpus}.get(part, lambda _: [])(rows)


def check_baseline(directory):
    """The manifest of a stored baseline, after refusing one with no manifest, another tool version or a missing part."""
    manifest_path = directory / "manifest.json"
    if not manifest_path.is_file():
        raise Refused(f"no baseline at {directory} (no manifest.json): run `lvbase.py make` or `send` it into this lab")
    manifest = json.loads(manifest_path.read_text())
    if manifest.get("tool_version") != VERSION:
        raise Refused(f"baseline {directory.name} was made by lvbase version {manifest.get('tool_version')}, this is {VERSION}: make it again")
    missing = [part for part in manifest.get("parts", []) if not any((directory / f"{part}{suffix}").is_file() for suffix in (".json", ".json.gz"))]
    if missing:
        raise Refused(f"baseline {directory.name} lacks {', '.join(missing)}")
    return manifest


def read_part(directory, part):
    plain = directory / f"{part}.json"
    return json.loads(plain.read_text() if plain.is_file() else gzip.decompress((directory / f"{part}.json.gz").read_bytes()))


def write_part(directory, part, data):
    text = json.dumps(data, sort_keys=True, separators=(",", ":"))
    if part == "corpus":
        (directory / "corpus.json.gz").write_bytes(gzip.compress(text.encode(), mtime=0))
    else:
        (directory / f"{part}.json").write_text(text)


def prune(store, keep=KEEP_HEADS):
    """Keep the `keep` newest baselines of the store (by the time their manifest names)."""
    made = []
    for directory in store.iterdir() if store.is_dir() else []:
        try:
            made.append((json.loads((directory / "manifest.json").read_text())["made"], directory))
        except (OSError, ValueError, KeyError):
            continue
    for _, directory in sorted(made, reverse=True)[keep:]:
        shutil.rmtree(directory)
        print(f"lvbase: dropped baseline {directory.name}, older than the {keep} newest")


# ---------------------------------------------------------------- make

def worktree(repository, reference, scratch):
    """A worktree at SHA, named by its tree without docs/ and requirements/: a commit that changes only those builds at the
    path of the one before, which a build's key pins."""
    sha = git(repository, "rev-parse", f"{reference}^{{commit}}")
    path = scratch / f"wt-{benchcache.tracked_tree(repository, benchcache.BUILD_UNPINNED, commit=sha)[0][:12]}"
    if not path.is_dir():
        require_room(scratch)
        subprocess.run(["git", "-C", str(repository), "worktree", "add", "--detach", str(path), sha], capture_output=True, text=True, check=True)
    elif git(path, "rev-parse", "HEAD") != sha:
        subprocess.run(["git", "-C", str(path), "checkout", "-q", "--force", "--detach", sha], capture_output=True, text=True, check=True)
    return path, sha


def drop_worktree(repository, path):
    subprocess.run(["git", "-C", str(repository), "worktree", "remove", "--force", str(path)], capture_output=True, check=False)


def tool_versions(tree):
    first = lambda command: (run(command, tree).stdout or "?").splitlines()[0]  # noqa: E731
    return {"host_cc": first(["cc", "--version"]), "valgrind": first(["valgrind", "--version"]), "python": sys.version.split()[0],
            "lvbase": hashlib.sha256(Path(__file__).read_bytes()).hexdigest()[:16]}


def repository_root():
    """The checkout lvbase runs in: the current directory's, so a copy of this file outside tools/ works too."""
    return Path(git(Path.cwd(), "rev-parse", "--show-toplevel"))


def make(options):
    repository = repository_root()
    store = Path(options.store)
    scratch = (store / "scratch").resolve()
    scratch.mkdir(parents=True, exist_ok=True)
    tree, sha = worktree(repository, options.sha, scratch)
    parts = options.parts
    manifest = {"tool_version": VERSION, "sha": sha, "made": utc_now(), "parts": parts, "minutes": {}, "only": options.only,
                "sizes": {"band": "480x480", "screens": "480x480", "ram": "480x480", "corpus": list(SIZES)}}
    stored, failures = {}, []
    try:
        manifest["tools"] = tool_versions(tree)
        started = time.time()
        if "chips" in parts:
            stored["chips"] = {chip: build_chip(tree, chip, image=True) for chip in CHIPS}
            manifest["minutes"]["chips"] = round((time.time() - started) / 60, 1)
        if set(parts) - {"chips"}:
            started = time.time()
            binaries = HostBuild(tree)
            manifest["state"] = binaries.state
            manifest["minutes"]["host_build"] = round((time.time() - started) / 60, 1)
            measure_host_parts(tree, binaries, options, parts, stored, manifest, scratch)
        for part in parts:
            failures += failed_rows(part, stored[part]["rows"] if part == "band" else stored[part])
        if failures:
            raise Refused(f"{len(failures)} failed rows, nothing stored:\n  " + "\n  ".join(failures[:40]))
        target = store / sha[:12]
        merge_earlier_parts(target, manifest)
        target.mkdir(parents=True, exist_ok=True)
        for part, data in stored.items():
            write_part(target, part, data)
        if "screens" in parts:
            shutil.rmtree(target / "screens", ignore_errors=True)
            shutil.copytree(options.screens, target / "screens")
        (target / "manifest.json").write_text(json.dumps(manifest, indent=1, sort_keys=True))
        prune(store)
        print(f"lvbase: baseline {sha[:12]} stored in {target} ({', '.join(parts)}; minutes {manifest['minutes']})")
    finally:
        if not options.keep_tree:
            drop_worktree(repository, tree)


def merge_earlier_parts(target, manifest):
    """Parts an earlier make of this sha and tool version stored stay beside the new ones; any other directory goes."""
    try:
        earlier = check_baseline(target)
    except (Refused, ValueError):
        earlier = None
    if not earlier or earlier["sha"] != manifest["sha"] or earlier.get("only") != manifest["only"]:
        shutil.rmtree(target, ignore_errors=True)
        return
    manifest["parts"] = [part for part in PARTS if part in set(earlier["parts"]) | set(manifest["parts"])]
    manifest["minutes"] = {**earlier["minutes"], **manifest["minutes"]}


def make_band(tree, binaries, corpus, only, jobs, scratch):
    """The stored band: the sample twice (with SWAPPED_DOCUMENTS again on a byte-swapped panel), every other document once."""
    sample, others = ([name for name in names if selected(name, only)] for names in band_documents(corpus))
    sample += [name + SWAPPED for name in corpus
               if selected(name, only) and Path(name).name in {f"{stem}.lumi.json" for stem in SWAPPED_DOCUMENTS}]
    plain = [name for name in sample + others if not name.endswith(SWAPPED)]
    patches = dict(zip(plain, parallel(lambda name: pick_patch(tree, binaries, name), plain, jobs)))
    rows = measure_band(tree, binaries, sample, patches, 2, jobs, scratch)
    rows.update(measure_band(tree, binaries, others, patches, 1, jobs, scratch))
    return {"patches": patches, "rows": rows, "sample": sample}


def measure_host_parts(tree, binaries, options, parts, stored, manifest, scratch):
    only = parse_only(options.only)
    corpus = load_module(tree, "corpus_parity").documents(tree, None)
    documents = [name for name in corpus if selected(name, only)]
    for part in parts:
        started = time.time()
        if part == "band":
            stored["band"] = make_band(tree, binaries, corpus, only, options.jobs, scratch)
        elif part == "screens":
            stored["screens"] = measure_screens(tree, binaries, Path(options.screens), 2, scratch)
        elif part == "ram":
            stored["ram"] = measure_ram(tree, binaries, documents, options.jobs)
        elif part == "corpus":
            stored["corpus"] = measure_corpus(tree, binaries, documents, options.jobs, scratch)
        else:
            continue
        manifest["minutes"][part] = round((time.time() - started) / 60, 1)


# ---------------------------------------------------------------- compare

def signed(value):
    return f"{value:+,}"


def percent(change, whole):
    return f"{100.0 * change / whole:+.3f} %" if whole else "n/a"


def flash_lines(base_chips, head_chips, image):
    lines = ["FLASH lumilang.c.obj compiled alone [chip, ccache off, each tree's flags from its own compile_commands.json]:"]
    for chip in CHIPS:
        if chip not in head_chips:
            lines.append(f"  {chip} not built: {CHIPS[0]} text rose by at most {LEAN_RISE} B (--both-chips builds it)")
            continue
        base, head = base_chips[chip], head_chips[chip]
        text_before, text_after = base["lumilang_object"]["text"], head["lumilang_object"]["text"]
        change = text_after - text_before
        gate = f"{GATE_BYTES - change} B under the {GATE_BYTES} B gate" if change <= GATE_BYTES else f"{change - GATE_BYTES} B OVER the {GATE_BYTES} B gate"
        same = "object identical" if base["lumilang_object_md5"] == head["lumilang_object_md5"] else "object differs"
        lines.append(f"  {chip} text {text_before:,} -> {text_after:,} B ({signed(change)} B, {gate}); "
                     + "; ".join(f"{section} {base['lumilang_object'][section]:,} -> {head['lumilang_object'][section]:,} B"
                                 for section in ("data", "bss")) + f"; {same}")
        added = sorted(set(head["flags"]) - set(base["flags"]))
        dropped = sorted(set(base["flags"]) - set(head["flags"]))
        if added or dropped:
            lines.append(f"    flags: head adds {' '.join(added) or 'nothing'}; drops {' '.join(dropped) or 'nothing'}")
        if image and "image" in head:
            lines.append(f"  {chip} linked panel image ({', '.join(SET)}) sections, base -> head:")
            for section in sorted(set(base["image"]) | set(head["image"])):
                before, after = base["image"].get(section, 0), head["image"].get(section, 0)
                if before or after:
                    lines.append(f"    {section} {before:,} -> {after:,} B ({signed(after - before)})")
    return lines


def band_verdicts(base_rows, head_rows):
    """Per row and phase: base run 1, the band |run 2 - run 1|, head, and lower/within/higher."""
    verdicts = []
    for name, head_runs in head_rows.items():
        base_runs = base_rows.get(name)
        if not base_runs or base_runs[0]["status"] != "ok" or head_runs[0]["status"] != "ok":
            continue
        for phase in PHASES:
            first, head = base_runs[0].get(phase), head_runs[0].get(phase)
            second = base_runs[1].get(phase) if len(base_runs) > 1 else None
            if first is None or head is None:
                continue
            band = abs(second - first) if second is not None else None
            change = head - first
            verdict = "lower" if change < -(band or 0) else "higher" if change > (band or 0) else "within"
            verdicts.append({"doc": name, "phase": phase, "base": first, "band": band, "head": head, "change": change, "verdict": verdict})
    return verdicts


def slower_line(row):
    where = "one base run, no band" if row["band"] is None else "OUTSIDE the band" if row["verdict"] != "within" else "inside the band"
    band = "" if row["band"] is None else f", band {row['band']:,}"
    return (f"    {row['doc']} {row['phase']}: {row['base']:,} -> {row['head']:,} Ir ({signed(row['change'])}, "
            f"{percent(row['change'], row['base'])} of the row){band}: {where}")


def faster_lines(verdicts, most=5):
    """The `most` largest rows faster than base, as the slower ones are written."""
    faster = sorted((verdict for verdict in verdicts if verdict["change"] < 0), key=lambda verdict: verdict["change"])[:most]
    return [f"  faster rows (the {len(faster)} largest):" if faster else "  faster rows: none"] + [slower_line(row) for row in faster]


def band_lines(verdicts, changed):
    lines = [f"BAND callgrind Ir inclusive [host, 480x480], {len({verdict['doc'] for verdict in verdicts})} documents; the band sample (EMPTY, "
             "every sixth corpus document, thermostat, turntable_house_v2, sonos_mixer, and seven documents again on a byte-swapped "
             "panel, named #rgb565-swapped) has two base runs and a row's band "
             "is |run 2 - run 1|, any other document one base run and no band:"]
    for phase in PHASES:
        rows = [verdict for verdict in verdicts if verdict["phase"] == phase]
        before, after = sum(row["base"] for row in rows), sum(row["head"] for row in rows)
        counts = {kind: sum(row["verdict"] == kind for row in rows) for kind in ("lower", "within", "higher")}
        lines.append(f"  {phase} summed over the {len(rows)} rows: {before:,} -> {after:,} Ir ({signed(after - before)}, "
                     f"{percent(after - before, before)} of the summed phase); lower {counts['lower']}, within the band "
                     f"{counts['within']}, higher {counts['higher']}, of {len(rows)}")
    slower = sorted((verdict for verdict in verdicts if verdict["change"] > 0), key=lambda verdict: -verdict["change"])
    lines.append(f"  slower rows ({len(slower)}, every one):" if slower else "  slower rows: none")
    lines += [slower_line(row) for row in slower]
    lines += faster_lines(verdicts)
    lines += [f"  OUTCOME CHANGED {name}: {status}" for name, status in changed]
    return lines


def screen_lines(base, head):
    lines = ["SCREENS the compared screens, base state then its step as the patch [host callgrind Ir, 480x480; RAM wasm32, 480x480]:"]
    sums = {key: [0, 0] for key in ("build", "first draw", "patch", "RAM after build")}
    for name in sorted(head):
        if name not in base:
            continue
        def figures(row):
            run_row, ram = row["runs"][0], row["ram"]
            return {"build": run_row["build"], "first draw": run_row["build"] + run_row["draw"], "patch": run_row["patch"] or 0,
                    "RAM after build": ram.get("after_build", 0)}
        before, after = figures(base[name]), figures(head[name])
        band = abs((base[name]["runs"][1]["build"] + base[name]["runs"][1]["draw"]) - before["first draw"])
        cells = []
        for key in sums:
            sums[key][0] += before[key]
            sums[key][1] += after[key]
            unit = " B" if key.startswith("RAM") else ""
            cells.append(f"{key} {before[key]:,} -> {after[key]:,}{unit} ({signed(after[key] - before[key])})")
        lines.append(f"  {name}: " + "; ".join(cells) + f"; first-draw band {band:,}")
    lines.append("  summed over the screens: " + "; ".join(
        f"{key} {before:,} -> {after:,} ({signed(after - before)}, {percent(after - before, before)} of the sum)" for key, (before, after) in sums.items()))
    return lines


def ram_lines(base, head):
    common = [name for name in head if name in base and head[name]["status"] == "ok" and base[name]["status"] == "ok"]
    before = sum(base[name]["after_build"] for name in common)
    after = sum(head[name]["after_build"] for name in common)
    changes = sorted(((head[name]["after_build"] - base[name]["after_build"], name) for name in common), key=lambda pair: -abs(pair[0]))
    lines = [f"RAM after build, LumiLang heap + LVGL pool [wasm32, 480x480], summed over the {len(common)} corpus documents both measured: "
             f"{before:,} -> {after:,} B ({signed(after - before)} B, {percent(after - before, before)} of the sum); "
             f"lower {sum(change < 0 for change, _ in changes)}, equal {sum(change == 0 for change, _ in changes)}, higher {sum(change > 0 for change, _ in changes)}, of {len(common)}"]
    lines += [f"    {name}: {base[name]['after_build']:,} -> {head[name]['after_build']:,} B ({signed(change)})" for change, name in changes[:5] if change]
    lines += [f"  OUTCOME CHANGED {name}: {base.get(name, {}).get('status')} -> {head[name]['status']}" for name in head
              if head[name]["status"] != base.get(name, {}).get("status")]
    return lines


def corpus_difference(before, after, parity):
    """What differs in one case, in words; empty when picture, dump and outcome are alike."""
    if before is None:
        return ["new in the head"]
    moved, fields = parity.rows_differing(before["rows"], after["rows"])
    said = ["picture differs"] if before["pixels"] != after["pixels"] else []
    if moved:
        said.append(f"{moved} dump rows differ ({', '.join(sorted(fields)[:6])})")
    if (before["error"] or "")[:60] != (after["error"] or "")[:60] or before["refused"] != after["refused"]:
        said.append(f"outcome {before['refused'] or before['error'] or 'drawn'} -> {after['refused'] or after['error'] or 'drawn'}")
    return said


def corpus_lines(base, head, parity):
    lines = ["PIXELS AND DUMPS [host render harness, lumen-dark, dpi 150], head against the stored picture hashes and dump rows:"]
    for size in SIZES:
        keys = [key for key in head if key.endswith("@" + size)]
        differing = [(key, said) for key in keys for said in [corpus_difference(base.get(key), head[key], parity)] if said]
        refused = (sum(1 for key in keys if base.get(key, {}).get("refused")), sum(1 for key in keys if head[key]["refused"]))
        lines.append(f"  {size}: identical {len(keys) - len(differing)} of {len(keys)}; refused base {refused[0]} -> head {refused[1]}")
        lines += [f"    {key}: " + "; ".join(said) for key, said in differing]
    return lines


def resolve_tree(repository, reference, scratch):
    path = Path(reference)
    if path.is_dir():
        return path.resolve(), git(path, "rev-parse", "HEAD"), bool(git(path, "status", "--short", "--untracked-files=no")), False
    tree, sha = worktree(repository, reference, scratch)
    return tree, sha, False, True


def parse_only(text):
    if not text:
        return []
    # is_file raises ENAMETOOLONG for a list longer than a file name; isfile answers False for it.
    return Path(text).read_text().split() if os.path.isfile(text) else [part for part in text.split(",") if part]


def compare(options):
    repository = repository_root()
    store = Path(options.store)
    directory = store / options.sha[:12]
    manifest = check_baseline(directory)
    parts = [part for part in options.parts if part in manifest["parts"]]
    scratch = (store / "scratch").resolve()
    scratch.mkdir(parents=True, exist_ok=True)
    tree, sha, dirty, made_tree = resolve_tree(repository, options.tree, scratch)
    only = parse_only(options.only)
    print(f"lvbase compare: baseline {manifest['sha'][:12]} (made {manifest['made']}"
          + (f", limited to {manifest['only']}" if manifest.get("only") else "") + f") -> head {options.tree} {sha[:12]}"
          + (" with uncommitted changes" if dirty else "") + (f", only {len(only)} document patterns" if only else ""))
    try:
        require_room(tree)
        lines = compare_parts(tree, directory, parts, options, only, scratch, manifest.get("state"))
    finally:
        if made_tree and not options.keep_tree:
            drop_worktree(repository, tree)
    print("\n".join(lines))


def compare_chips(tree, base_chips, options):
    """esp32c3-4mb, and esp32s3-4mb when the first rose past the lean proof's 128 B, asked for, or the images are linked."""
    head_chips = {CHIPS[0]: build_chip(tree, CHIPS[0], image=options.image)}
    rise = head_chips[CHIPS[0]]["lumilang_object"]["text"] - base_chips[CHIPS[0]]["lumilang_object"]["text"]
    if options.both_chips or options.image or rise > LEAN_RISE:
        head_chips[CHIPS[1]] = build_chip(tree, CHIPS[1], image=options.image)
    return flash_lines(base_chips, head_chips, options.image)


def compare_band(tree, binaries, base, only, jobs, scratch):
    names = [name for name in base["rows"] if selected(name, only)] if only else base["sample"]
    rows = measure_band(tree, binaries, names, base["patches"], 1, jobs, scratch)
    refuse_across_theme([(name, base["rows"][name][0], runs[0]) for name, runs in rows.items()])
    changed = [(name, f"{base['rows'][name][0]['status']} -> {runs[0]['status']}") for name, runs in rows.items()
               if runs[0]["status"] != base["rows"][name][0]["status"]]
    return band_lines(band_verdicts(base["rows"], rows), changed)


def compare_parts(tree, directory, parts, options, only, scratch, state=None):
    lines, started = [], time.time()
    if "chips" in parts:
        lines += compare_chips(tree, read_part(directory, "chips"), options)
    binaries = HostBuild(tree) if set(parts) - {"chips"} else None
    if binaries:
        check_state(state, binaries.state)
    if "band" in parts:
        lines += compare_band(tree, binaries, read_part(directory, "band"), only, options.jobs, scratch)
    if "screens" in parts:
        base_screens = read_part(directory, "screens")
        head_screens = measure_screens(tree, binaries, directory / "screens", 1, scratch)
        refuse_across_theme([(name, base_screens[name]["runs"][0], row["runs"][0]) for name, row in head_screens.items() if name in base_screens])
        lines += screen_lines(base_screens, head_screens)
    documents = [name for name in load_module(tree, "corpus_parity").documents(tree, None) if not only or selected(name, only)]
    if "ram" in parts:
        lines += ram_lines(read_part(directory, "ram"), measure_ram(tree, binaries, documents, options.jobs))
    if "corpus" in parts:
        head = measure_corpus(tree, binaries, documents, options.jobs, scratch, keep=options.keep_pictures)
        lines += corpus_lines(read_part(directory, "corpus"), head, load_module(tree, "corpus_parity"))
    lines.append(f"lvbase compare took {(time.time() - started) / 60:.1f} min")
    return lines


# ---------------------------------------------------------------- moving baselines between a lab and the store

def lab_command(lab, *words, **keywords):
    return subprocess.run(["lab", *words], env=dict(os.environ, LAB=lab if lab.startswith("esp32-lab-") else f"esp32-lab-{lab}"),
                          check=True, **keywords)


def send(options):
    directory = Path(options.store) / options.sha[:12]
    check_baseline(directory)
    lab_command(options.lab, "push", str(directory), "/workspace/.tmp/lvbase")
    for tool in ("lvbase.py", "benchnode.py", "benchcache.py", "benchcache_reads.c"):
        lab_command(options.lab, "put", f"/workspace/.tmp/lvbase/{tool}", input=(Path(__file__).resolve().parent / tool).read_bytes())
    print(f"lvbase: baseline {directory.name}, this lvbase.py and the tools it imports are in {options.lab} under /workspace/.tmp/lvbase")


def unpack(packed, store, name):
    """A fetched baseline's files and directories under NAME/, refusing anything else (Python 3.11 has no tar filter)."""
    with tarfile.open(fileobj=io.BytesIO(packed), mode="r:gz") as unpacked:
        members = unpacked.getmembers()
        strays = [member.name for member in members if not (member.isfile() or member.isdir())
                  or Path(member.name).parts[:1] != (name,) or ".." in Path(member.name).parts]
        if strays:
            raise Refused(f"the archive of {name} holds {', '.join(strays[:5])}: nothing extracted")
        unpacked.extractall(store, members=members)


def fetch(options):
    name = options.sha[:12]
    archive = f"/workspace/.tmp/lvbase/{name}.tgz"
    lab_command(options.lab, "sh", f"tar czf {archive} -C /workspace/.tmp/lvbase {name}")
    packed = lab_command(options.lab, "get", archive, capture_output=True).stdout
    lab_command(options.lab, "sh", f"rm {archive}")
    store = Path(options.store)
    store.mkdir(parents=True, exist_ok=True)
    unpack(packed, store, name)
    check_baseline(store / name)
    prune(store)
    print(f"lvbase: baseline {name} stored in {store / name}")


def arguments(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    for name in ("make", "compare", "send", "fetch"):
        command = commands.add_parser(name)
        command.add_argument("sha", help="the integration head the baseline is (or is to be) of")
        if name == "compare":
            command.add_argument("tree", help="the head: a directory, or a ref checked out as a worktree")
        if name in ("send", "fetch"):
            command.add_argument("lab", help="the lab, as labctl ls names it")
            command.add_argument("--store", required=True, help="the baseline store on this side")
            continue
        command.add_argument("--store", help="the baseline store (default: .tmp/lvbase of this checkout)")
        command.add_argument("--parts", default=",".join(PARTS), type=lambda text: [part for part in text.split(",") if part in PARTS])
        command.add_argument("--jobs", type=int, default=2)
        command.add_argument("--keep-tree", action="store_true", help="leave the worktree and its build output")
        command.add_argument("--only", help="a file of document paths, or a comma list of path parts")
        command.add_argument("--no-cache", action="store_true", help="measure every row fresh and store nothing (benchcache.py)")
        if name == "make":
            command.add_argument("--screens", help="the compared screens: NAME.lumi.json, NAME.base.json, NAME.step.json")
        else:
            command.add_argument("--image", action="store_true", help="also link both chips' images (slower)")
            command.add_argument("--both-chips", action="store_true", help=f"build {CHIPS[1]} even when {CHIPS[0]} rose by {LEAN_RISE} B or less")
            command.add_argument("--keep-pictures", help="a directory for the head's pictures")
    options = parser.parse_args(argv)
    options.store = options.store or str(repository_root() / ".tmp" / "lvbase")
    if options.command == "make" and "screens" in options.parts and not options.screens:
        options.screens = str(Path(options.store) / "inputs" / "screens")
    return options


def main(argv=None):
    global CACHE
    options = arguments(benchnode.refuse_off_bench_node(sys.argv[1:] if argv is None else argv, ("make", "compare"), "lvbase"))
    if options.command in ("make", "compare"):
        CACHE = benchcache.tool_cache("lvbase", enabled=not options.no_cache)
    try:
        {"make": make, "compare": compare, "send": send, "fetch": fetch}[options.command](options)
    except Refused as why:
        print(f"lvbase: REFUSED: {why}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
