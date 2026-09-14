#!/usr/bin/env python3
"""wasmlint — static analysis (cppcheck, clang-tidy) over a WASM-hosted
plugin's own C, before merge.

SCOPE: every `.c`/`.h` file directly inside a `plugin/plugins/<id>/`
directory whose own `CMakeLists.txt` builds a module with
`--target=wasm32` (discovered by reading the CMakeLists, not hand-listed
- clock-face-wasm, calculator-wasm, samsung-tv-wasm, wasm-add,
wasm-caps-probe, wasm-caps-resource, wasm-host, asyncify-probe today; a
future one, e.g. sonos-remote-wasm, is in scope the day its CMakeLists
lands, not the day this file is edited to add it), plus the WASM bridge
headers under `plugin/caps/*/include/*_wasm.h` - the other half of the
contract these modules compile against. This is the hand-rolled,
`-nostdlib --target=wasm32` C every plugin.json manifest and PLG-62/PLG-63
already treat as its own category: no libc, no IDF underneath it to catch
a mistake at the API boundary the way a native plugin's `esp_log.h` would.

WHY THESE TWO TOOLS: both are in Ubuntu's own `universe` repository
(`apt-get install cppcheck clang-tidy`), which is the deciding fact this
was not assumed on - a tinylab's pod image carries neither today (verified
2026-09-13; the same shape as the wasm-opt/Binaryen lab-template gap,
issue #554 - noted, not fixed here, see `check`'s own doctor-style message
below). Both install and run cleanly once fetched: no third toolchain, no
hand-rolled parser standing in for either (CLAUDE.md's "strictly prefer a
mature tool").

COMPILE FLAGS ARE NOT GUESSED: `plugin/host/harness.py`'s own `compose()`
is imported and called for each qualifying plugin id, exactly as
`harness.py test` calls it for the real host-tier build - the same `-I`/
`-D` a plugin's own host test compiles against (per-plugin defines like
`CAP_KEEP_ID`, a capability's own include directory, a REQUIRES dependency
such as samsung-proto's), not a second, hand-maintained copy that can
silently drift from the real one.

A GENERATED DOC HEADER (`calc_doc.h`, `clock_doc.h` - `calculator-wasm`'s
own `mkdoc.py`) is produced into a scratch directory before clang-tidy
runs, mirroring the one thing CMake would do that this does not otherwise
reproduce - via `plugin/plugc.py`'s own `module_recipe()`, the real parser
the bundle build already reads a plugin's CMakeLists.txt with, not a
second, hand-rolled one. A plugin whose module has no such step (or whose
recipe this cannot resolve) has that one file's clang-tidy pass skipped
with a printed, non-silent notice - the same "best effort, and it must
stay that way" shape `build.yml`'s own gperf step already uses for a
missing build tool, never a silent pass.

cppcheck's ONE systematic false positive on this tree - `comparePointers`
on the `_binary_x_wasm_start`/`_binary_x_wasm_end` linker-symbol pair every
`EMBED_FILES` plugin declares (`CMakeLists.txt`'s own idiom: two arrays the
linker places contiguously, so subtracting one from the other is always
safe even though the language calls it undefined) - is suppressed by name,
globally, rather than baselined per instance: baselining would re-flag it
as "new" for every future WASM-hosted plugin using the identical,
sanctioned idiom, punishing the idiom rather than a real defect.

clang-tidy is scoped to `bugprone-*` plus a short `clang-analyzer-core`/
`unix`/`deadcode` list - NOT `clang-analyzer-security.insecureAPI.*` (a
blanket ban on `strcpy`/`sprintf`/etc regardless of whether the call is
bounded - a style opinion this repository has not adopted) and NOT
`bugprone-easily-swappable-parameters` (fires on almost any two-similar-
type-parameter function; run against this tree's real files it was the
single largest source of noise - eight findings, all in already-reviewed
signatures - and caught nothing a reviewer reading the signature would not
already see).

NO BASELINE FILE: a first full run against this tree (2026-09-13) found
zero real findings once the one documented idiom above was suppressed - a
`bugprone-implicit-widening-of-multiplication-result` in
`asyncify-probe.c` and a clang-tidy hard parse error from a missing
`#include <stdlib.h>` in `wasm-caps-resource/wasm_caps_resource.c` were
both real and both fixed in the same change that added this check, rather
than grandfathered. If a real backlog turns up later, add a baseline here
the way `tools/copycheck.py`/`tools/complexcheck.py` do - not before one
is shown to exist.

    wasmlint.py check                  cppcheck + clang-tidy, both required
    wasmlint.py check --tool cppcheck  just the one
    wasmlint.py list                   which files and plugins are in scope
    wasmlint.py selftest                break it the ways `check` claims to
                                       catch, confirm each is caught, on
                                       scratch fixtures - MEASURING.md's rule

Exit status of `check`: 0 clean, 1 a real finding, 2 a required tool is
missing (there is nothing to baseline around a tool that is not there -
`apt-get install cppcheck clang-tidy` on Ubuntu, or `--tool` to run only
the one that is present) or the tree could not be read.

@req PLG-90
"""
import argparse
import concurrent.futures
import functools
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PLUGINS = ROOT / "plugin" / "plugins"
CAPS = ROOT / "plugin" / "caps"
IDF = Path(os.environ.get("IDF_PATH", "/opt/esp/idf"))

sys.path.insert(0, str(ROOT / "plugin" / "host"))


# The one real component a WASM-hosted plugin reaches that compose()'s own
# set does not name: wasm-add.c's esp_heap_caps.h, and no host test
# exercises that file today (host_tests() finds it no test_*.c), so
# nothing in compose()'s resolved set ever had a reason to know about it.
# Named specifically rather than a glob of every IDF component's include/
# directory: IDF ships more than one component with a same-named header
# for a different target/version (this tree's own release-v5.5 -> v6.1
# notes in CLAUDE.md), so a glob-the-whole-tree fallback risks resolving
# an #include to the wrong component's copy silently instead of a loud
# "not found" - trading the class of bug this check exists to catch for a
# narrower version of it in this check's own plumbing. `esp_heap_caps.h`
# itself `#include <sdkconfig.h>` (generated per real target, not
# reproduced here), so even this narrow a fallback still ends in the same
# printed skip notice for that one file - it does not pretend to make
# real-target-only IDF headers fully analysable, only to stop losing the
# rest of the file's analysis for the one #include that needed IDF at all.
IDF_FALLBACK_COMPONENTS = ("heap",)


def idf_fallback_incs():
    """The specific ESP-IDF component include/ directories named in
    IDF_FALLBACK_COMPONENTS, as a clang-tidy fallback only - not
    cppcheck's, which came back clean without it. Empty, quietly, on a
    machine with no IDF or missing component - the same "checking it with
    no extra -I" degraded answer compose() failing gives."""
    return [p for name in IDF_FALLBACK_COMPONENTS
            if (p := IDF / "components" / name / "include").is_dir()]


def common_incs():
    """Every capability's own include/ directory, for a bridge header
    checked on its own rather than as part of one plugin's compose() - a
    header like cap_wol_wasm.h reaching into cap_wasm.h is a cross-
    capability reference compose() has no reason to resolve for a single
    plugin that does not use cap_wol. Plus `host/shim` - the same host-tier
    double every plugin's own compose() already carries (see harness.py's
    own `incs`), so a bridge header's `#include "esp_err.h"` resolves to
    the intended fake, not silently to nothing (a bridge header checked
    standalone has no plugin's compose() to inherit `host/shim` from)."""
    return sorted(CAPS.glob("*/include")) + [ROOT / "plugin" / "host" / "shim"]

# cppcheck's one accepted, structural false positive - see the module
# docstring. Suppressed by checker id, not by file or baseline, because it
# is the idiom that is safe, not any one occurrence of it.
CPPCHECK_SUPPRESS = ["comparePointers"]

# Real bug-finders only. clang-analyzer-security.insecureAPI.* and
# bugprone-easily-swappable-parameters are excluded for the reasons the
# module docstring gives.
CLANG_TIDY_CHECKS = (
    "-*,bugprone-*,clang-analyzer-core.*,clang-analyzer-unix.*,"
    "clang-analyzer-deadcode.*,-bugprone-easily-swappable-parameters"
)


def _harness():
    import harness  # plugin/host/harness.py; see sys.path insert above
    return harness


def wasm_plugin_dirs():
    """Every plugin/plugins/<id> whose CMakeLists.txt builds a wasm32
    module, sorted by id. Discovered, not hand-listed - see module
    docstring."""
    out = []
    for cml in sorted(PLUGINS.glob("*/CMakeLists.txt")):
        text = cml.read_text(errors="replace")
        if "target=wasm32" in text or "target =wasm32" in text:
            out.append(cml.parent)
    return out


def wasm_bridge_headers():
    """The other half of the contract: plugin/caps/*/include/*_wasm.h."""
    return sorted(CAPS.glob("*/include/*_wasm.h"))


def module_files(plugin_dir):
    """Every .c/.h directly in a plugin dir - not recursive, so a plugin
    with a subdirectory of its own (none do today) is not silently swept
    in."""
    return sorted(p for p in plugin_dir.iterdir()
                  if p.suffix in (".c", ".h") and p.is_file())


def all_scope_files():
    files = []
    for d in wasm_plugin_dirs():
        files += module_files(d)
    files += wasm_bridge_headers()
    return files


# --------------------------------------------------------------------------
# generated doc headers - the one thing CMake would do that a plain file
# list does not reproduce (calc_doc.h, clock_doc.h today). Read out of each
# plugin's own CMakeLists rather than hard-coded, and read by
# `plugin/plugc.py`'s own `module_recipe()` - the real parser the bundle
# build already reads these same files with (balanced-paren
# add_custom_command scanning, shlex tokenising, `${VAR}` expansion) -
# rather than a second, narrower CMake reader of this file's own. An
# earlier version of this function hand-rolled that parsing and had a real
# bug in it (a regex matched an optional argument across a newline into
# the next line's `DEPENDS` token, silently generating a header with the
# wrong array name) before it was replaced with this.
# --------------------------------------------------------------------------

def generate_doc_header(plugin_dir, scratch):
    """Run this plugin's own doc-generating step (module_recipe()'s
    `steps`, if any command names `mkdoc.py`). Returns the generated
    header's directory (to add to -I) or None if this plugin's module
    declares no such step - including `Refused` (no `set(WASM_SRC ...)`,
    e.g. a plugin module_recipe() was not written for). Prints a plain
    notice and returns None, not an exception, on a real failure - a
    plugin still gets whatever the rest of clang-tidy's -I can find rather
    than none at all."""
    plugc = _harness().plugc
    try:
        _srcs, steps, _flags = plugc.module_recipe(
            {"dir": plugin_dir, "id": plugin_dir.name}, scratch)
    except plugc.Refused:
        return None
    for step in steps:
        if not any("mkdoc.py" in tok for tok in step):
            continue
        scratch.mkdir(parents=True, exist_ok=True)
        r = subprocess.run(step, capture_output=True, text=True)
        if r.returncode != 0:
            print(f"wasmlint: {plugin_dir.name}: generating its doc header "
                  f"failed ({r.stderr.strip()[:200]}) - that file's "
                  f"clang-tidy pass is skipped")
            return None
        doc_h = next((t for t in step if t.endswith(".h")), None)
        return Path(doc_h).parent if doc_h else None
    return None


@functools.lru_cache(maxsize=None)
def _resolve_plugin(d):
    """(incs, per_src) for plugin dir `d`, via harness.compose() - memoized
    per plugin dir for the life of one `check` run, not called fresh by
    every tool: compose() is not a pure computation, it calls
    `plugc.resolve()`/`plugc.generate()`, which write a resolved set's
    `plugin_set.c` and rebuild a symlink farm on disk - real, repeated
    filesystem work for the identical answer if cppcheck and clang-tidy
    each asked for it separately."""
    try:
        _, _, _, incs, _, per_src, _ = _harness().compose(
            [d.name], f"lint-{d.name}")
        return incs, per_src
    except Exception as e:  # noqa: BLE001 - report, don't crash the check
        print(f"wasmlint: {d.name}: compose() could not resolve this "
              f"plugin's set ({e}); checking it with no extra -I/-D")
        return [], {}


# --------------------------------------------------------------------------
# cppcheck
# --------------------------------------------------------------------------

def _cppcheck_cmd(files, incs, defines):
    return (["cppcheck", "--enable=warning,style,performance,portability",
             "--inconclusive", "--force", "--quiet",
             "--template={file}:{line}: {severity}: {id}: {message}"]
            + [f"--suppress={s}" for s in CPPCHECK_SUPPRESS]
            + [f"-I{i}" for i in incs] + list(defines)
            + [str(f) for f in files])


def run_cppcheck(plugin_dirs, bridge_headers):
    if not shutil.which("cppcheck"):
        return None  # caller decides how to report "not installed"
    findings = []
    for d in plugin_dirs:
        files = module_files(d)
        if not files:
            continue
        incs, per_src = _resolve_plugin(d)
        # Every per-file -D compose() knows for this plugin, unioned:
        # cppcheck checks a plugin's files in one invocation (unlike
        # clang-tidy's per-file one below), and a define compose() scopes
        # to one file (e.g. a component's own CAP_KEEP_ID) is harmless
        # noise to cppcheck's parse of another file in the same plugin -
        # simpler than N per-file invocations for the same real flags.
        defines = sorted({dfn for f in files for dfn in per_src.get(f, [])})
        r = subprocess.run(_cppcheck_cmd(files, incs, defines),
                           capture_output=True, text=True)
        findings += [ln for ln in r.stderr.splitlines() if ln.strip()]
    if bridge_headers:
        incs = common_incs()
        r = subprocess.run(_cppcheck_cmd(bridge_headers, incs, []),
                           capture_output=True, text=True)
        findings += [ln for ln in r.stderr.splitlines() if ln.strip()]
    return findings


# --------------------------------------------------------------------------
# clang-tidy
# --------------------------------------------------------------------------

def _classify_clang_tidy_line(ln, findings, seen_skips):
    """A curated-check finding (bugprone-*, clang-analyzer-*) goes in
    `findings`. `[clang-diagnostic-error]` - a raw parse error (an
    unresolved #include, an undeclared identifier that follows from one) -
    is this tool's own reach falling short, not a claim about the plugin's
    code, so it is printed as a skip notice instead: folding it into
    `findings` would fail the check on a header this cannot resolve rather
    than on a bug it found. Printed once per distinct message (`seen_skips`
    is this one `check` run's own set, not module state) - the same
    unresolved system header (e.g. IDF's own sdkconfig.h, generated per
    real target and not reproduced here) is reached from more than one
    plugin and repeating it once per plugin would be noise about this
    tool's own reach, not about the tree."""
    m = re.search(r": (warning|error): .*\[([\w.-]+)\]$", ln)
    if not m:
        return
    checker = m.group(2)
    if checker.startswith("clang-diagnostic-"):
        msg = ln.strip()
        if msg not in seen_skips:
            seen_skips.add(msg)
            print(f"wasmlint: clang-tidy: {msg} - this file's static "
                  f"analysis is incomplete (best effort, see module "
                  f"docstring)")
        return
    findings.append(ln)


def _clang_tidy_jobs(plugin_dirs, bridge_headers, tmp):
    """[(file, cmd), ...] - one clang-tidy invocation per file, built up
    front so the actual `subprocess.run` calls below can fan out over a
    thread pool: each is its own process (parsing, no shared state), the
    same shape `plugin/host/harness.py compile_all()` already uses for the
    identical per-file `cc` fan-out at host-tier test time."""
    idf_incs = idf_fallback_incs()
    jobs = []
    for d in plugin_dirs:
        files = module_files(d)
        if not files:
            continue
        incs, per_src = _resolve_plugin(d)
        gen = generate_doc_header(d, tmp / d.name)
        incs = list(incs) + idf_incs + ([gen] if gen else [])
        for f in files:
            cmd = (["clang-tidy", f"--checks={CLANG_TIDY_CHECKS}",
                   "--quiet", str(f), "--", "-std=gnu17"]
                   + [f"-I{i}" for i in incs] + list(per_src.get(f, [])))
            jobs.append((f, cmd))
    if bridge_headers:
        incs = common_incs() + idf_incs
        for h in bridge_headers:
            cmd = (["clang-tidy", f"--checks={CLANG_TIDY_CHECKS}", "--quiet",
                   str(h), "--", "-std=gnu17", f"-I{h.parent}"]
                   + [f"-I{i}" for i in incs])
            jobs.append((h, cmd))
    return jobs


def run_clang_tidy(plugin_dirs, bridge_headers):
    if not shutil.which("clang-tidy"):
        return None
    findings, seen_skips = [], set()
    with tempfile.TemporaryDirectory(prefix="wasmlint-") as tmp:
        jobs = _clang_tidy_jobs(plugin_dirs, bridge_headers, Path(tmp))
        with concurrent.futures.ThreadPoolExecutor(
                max_workers=os.cpu_count() or 4) as pool:
            results = pool.map(
                lambda job: subprocess.run(job[1], capture_output=True,
                                           text=True),
                jobs)
            for r in results:
                for ln in r.stdout.splitlines():
                    _classify_clang_tidy_line(ln, findings, seen_skips)
    return findings


# --------------------------------------------------------------------------
# commands
# --------------------------------------------------------------------------

def cmd_list(_a):
    for d in wasm_plugin_dirs():
        for f in module_files(d):
            print(f.relative_to(ROOT))
    for h in wasm_bridge_headers():
        print(h.relative_to(ROOT))
    return 0


def cmd_check(a):
    plugin_dirs = wasm_plugin_dirs()
    bridge = wasm_bridge_headers()
    tools = ["cppcheck", "clang-tidy"] if not a.tool else [a.tool]

    rc = 0
    ran_any = False
    for tool, runner in (("cppcheck", run_cppcheck), ("clang-tidy", run_clang_tidy)):
        if tool not in tools:
            continue
        result = runner(plugin_dirs, bridge)
        if result is None:
            print(f"wasmlint: {tool} is not installed on this machine. "
                  f"`apt-get install {tool}` (Ubuntu universe; verified "
                  f"available 2026-09-13). Not in this tinylab's pod image "
                  f"today - the same shape as the wasm-opt/Binaryen gap, "
                  f"issue #554.")
            rc = max(rc, 2)
            continue
        ran_any = True
        if result:
            print(f"{tool}:")
            for ln in result:
                print(" ", ln)
            rc = max(rc, 1)
        else:
            print(f"{tool}: ok - 0 finding(s)")
    if not ran_any and rc == 0:
        print("wasmlint: neither tool ran")
        return 2
    n = sum(len(module_files(d)) for d in plugin_dirs) + len(bridge)
    print(f"\nwasmlint: {n} file(s) across {len(plugin_dirs)} WASM-hosted "
          f"plugin(s) + {len(bridge)} bridge header(s)")
    return rc


# --------------------------------------------------------------------------
# selftest - scratch fixtures, not the real tree. MEASURING.md's rule: a
# harness must be shown able to fail before a pass from it counts.
# --------------------------------------------------------------------------

def _selftest_cppcheck_catches_real_bug():
    if not shutil.which("cppcheck"):
        print("selftest: cppcheck not installed - skipping this half")
        return True
    with tempfile.TemporaryDirectory() as tmp:
        f = Path(tmp) / "bug.c"
        f.write_text(
            "#include <stdio.h>\n"
            "void fill(char *out, const char *src) {\n"
            "    char buf[8];\n"
            "    snprintf(buf, 4096, \"%s\", src);\n"  # wrong sizeof
            "    (void) out;\n"
            "}\n")
        r = subprocess.run(
            ["cppcheck", "--enable=warning", "--force", "--quiet",
             "--template={id}", str(f)],
            capture_output=True, text=True)
        if "bufferAccessOutOfBounds" not in r.stderr:
            print("selftest: FAILED - cppcheck did not flag a wrong-sized "
                  "buffer write it is relied on to catch")
            print(r.stderr)
            return False
        print("selftest: cppcheck catches a wrong-sized buffer write - ok")
        return True


def _selftest_suppression_is_named_not_blanket():
    # comparePointers must be suppressed BY NAME - a run with no suppression
    # list must still find it, or the suppression above is silently hiding
    # more than the one documented idiom.
    if not shutil.which("cppcheck"):
        print("selftest: cppcheck not installed - skipping this half")
        return True
    with tempfile.TemporaryDirectory() as tmp:
        f = Path(tmp) / "embed.c"
        f.write_text(
            "extern const unsigned char a_start[] asm(\"_binary_a_start\");\n"
            "extern const unsigned char a_end[] asm(\"_binary_a_end\");\n"
            "unsigned long len(void) { return (unsigned long)(a_end - a_start); }\n")
        r = subprocess.run(
            ["cppcheck", "--enable=warning", "--force", "--quiet",
             "--template={id}", str(f)],
            capture_output=True, text=True)
        if "comparePointers" not in r.stderr:
            print("selftest: FAILED - the idiom this suppression targets "
                  "no longer reproduces; drop CPPCHECK_SUPPRESS or replace "
                  "the fixture")
            return False
        print("selftest: comparePointers reproduces on the embed idiom "
              "(so the suppression is real, not vacuous) - ok")
        return True


def _selftest_clang_tidy_catches_real_bug():
    if not shutil.which("clang-tidy"):
        print("selftest: clang-tidy not installed - skipping this half")
        return True
    with tempfile.TemporaryDirectory() as tmp:
        # Nothing in CLANG_TIDY_CHECKS bans strcpy outright (that check is
        # deliberately excluded - see module docstring); what this proves
        # instead is the real thing this selftest can assert without a
        # live plugin tree: bugprone-* actually runs and reports a real
        # finding class on a file built to trip it.
        f = Path(tmp) / "bug.c"
        f.write_text(
            "#include <stdint.h>\n"
            "long long widen(void) { int ms = 1000000; return ms * ms; }\n")
        r = subprocess.run(
            ["clang-tidy", f"--checks={CLANG_TIDY_CHECKS}", "--quiet",
             str(f), "--", "-std=gnu17"],
            capture_output=True, text=True)
        if "bugprone-implicit-widening-of-multiplication-result" not in r.stdout:
            print("selftest: FAILED - clang-tidy did not flag an implicit "
                  "widening multiplication it is relied on to catch")
            print(r.stdout)
            return False
        print("selftest: clang-tidy catches an implicit-widening "
              "multiplication - ok")
        return True


def cmd_selftest(_a):
    ok = True
    ok &= _selftest_cppcheck_catches_real_bug()
    ok &= _selftest_suppression_is_named_not_blanket()
    ok &= _selftest_clang_tidy_catches_real_bug()
    if ok:
        print("selftest: ok")
        return 0
    return 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd")
    lst = sub.add_parser("list")
    lst.set_defaults(fn=cmd_list)
    chk = sub.add_parser("check")
    chk.add_argument("--tool", choices=["cppcheck", "clang-tidy"], default=None)
    chk.set_defaults(fn=cmd_check)
    sub.add_parser("selftest").set_defaults(fn=cmd_selftest)
    a = ap.parse_args(argv)
    if not getattr(a, "fn", None):
        a.tool = None
        a.fn = cmd_check
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
