#!/usr/bin/env python3
# @req PLG-29
# @req PLG-20
# @req PLG-38
"""
The floor every plugin module has to clear, and the register of what clears it.

A per-plugin test says what its author thought to check. That is worth having
and it is not enough, because the things that go wrong with a module are the
same things every time and none of them is specific to what the plugin does: a
module that exports four of the five entry points and a fifth name nobody
meant to publish; one that keeps state across a stop, so the second open of an
app is not the first; one that draws a document the panel cannot render; one
that traps and takes the screen with it; one that does not give its memory
back. Six checks, one set of them, run over every module in the tree - and a
new plugin joins by adding one line to the register below.

This is the parameterised half. plugin/test/wasm_conformance.c is the driver
that runs a module through the six, and it knows nothing about any plugin;
what is here is which modules exist, how each one is built, and the two checks
that are about the file rather than about running it: the export list, and
whether the document the module draws survives lumilangcheck and
lumilang/uicheck.py.

Runs on a host, in a tinylab, over WAMR's classic interpreter - the same
interpreter the device runs, built once per node and mounted read-only. No
emulator, no board.

    python3 plugin/test/test_wasm_conformance.py [plugin...]
    python3 plugin/host/harness.py conform [plugin...]
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
PLUGINS = ROOT / "plugin" / "plugins"
LUMILANG = ROOT / "lumilang"
sys.path.insert(0, str(ROOT / "plugin" / "host"))
sys.path.insert(0, str(ROOT / "plugin"))
sys.path.insert(0, str(ROOT / "tools"))
import fetchdep                                             # noqa: E402
import harness                                              # noqa: E402
import wasmcheck                                            # noqa: E402


# --------------------------------------------------------------------------
# the register
# --------------------------------------------------------------------------

def module(pid, kind="contract", verbs=None, probe=None, trap=None, why=None):
    return dict(pid=pid, kind=kind, verbs=verbs, probe=probe, trap=trap, why=why)


# One line per plugin, and that is the whole cost of joining: everything else -
# how the module is compiled, what it embeds, which flags it links with - is
# read out of the plugin's own CMakeLists.txt, because a second copy of the
# build line here would be a second answer to what the module is.
#
#   kind=contract  the module carries the plugin contract: five exports by
#                  agreed name, and a document out of plug_view.
#   kind=raw       a module that is not a plugin. wasm-add is the phase-one
#                  measurement - one export, no imports - and it is held to
#                  everything that does not need the contract, because "this
#                  one is special" is how a floor stops being a floor.
#   kind=none      the plugin ships no module at all. It is in the register
#                  rather than absent from it so that the table says why, and
#                  so that a module appearing in one of them later is a change
#                  to this line rather than a plugin nobody noticed.
#   kind=resource  a raw module (held to the same exports/trap/ram checks)
#                  that additionally opens a native resource through
#                  cap_wasm_async.h and traps before closing it - the
#                  "resource" column, gated on this kind, is what checks
#                  cap_wasm's fault() released it instead of leaking it.
#   kind=suspend   a raw module (same again) that additionally imports a verb
#                  its plugin declared blocking, so the build asyncified it -
#                  the "suspend" column, gated on this kind, is what checks it
#                  unwinds, stays callable while suspended, and comes back
#                  with every local intact.
REGISTER = [
    module("calculator-wasm", verbs="d.7 op.+ d.5 eq"),
    # The generic host's module is the calculator's, built from the
    # calculator's source with the calculator's link line, so it is held to
    # exactly the same six checks. A difference here would mean the two had
    # drifted into different modules, which is the one thing that would make
    # "the host runs it identically" untestable.
    module("wasm-host", verbs="d.7 op.+ d.5 eq"),
    # The first module in the tree whose imports include a capability.
    # Nothing registers a clock on this tier, so cap_time answers UNASKED
    # and the empty string, the face draws its own "no network yet", and
    # the determinism check has something fixed to compare. The synced
    # branch - cap_time_hhmm carrying real bytes back into a module - is
    # not covered here; fake_cap_time.c can script it and nothing does.
    module("clock-face-wasm"),
    module("wasm-add", kind="raw", probe="add:2,3=5", trap="boom:1,0"),
    module("wasm-caps-probe", kind="raw", probe="probe_sum:0,0=227"),
    module("wasm-caps-resource", kind="resource", trap="boom:1,0"),
    # The first module in the tree that WAITS. Held to everything a raw module
    # is held to - it loads, runs, is deterministic, gives its memory back -
    # and to one more, gated on this kind: run probe_hello twice from the same
    # instance, once with the blocking verb answering and once with it
    # declining three times, and check the totals match. That comparison is
    # the check; counting suspensions is not, because a mis-scoped asyncify
    # returns a wrong number rather than trapping. @req PLG-64
    module("asyncify-probe", kind="suspend", probe="probe_hello:2,3=371"),
    # The first module in the tree that waits on a CAPABILITY. It is `raw`
    # rather than `suspend`: the suspend column drives the wait from the host
    # side, and this module's two blocking verbs wait on a socket, which this
    # tier has no peer for. What it is held to here is everything that does not
    # need one - it loads, its exports are what its build line says, it is
    # deterministic, it gives its memory back - plus the asyncify ratchet over
    # its instrumented bytes, which is where a scope that quietly widened would
    # show up. The waiting itself is asserted in test_qemu.py's `samsungwasm`,
    # against a mock television on the other side of slirp. @req PLG-64
    module("samsung-tv-wasm", kind="raw", probe="tv_alive:0,0=7301"),
    # Its i2c and uart imports reach the real cap_i2c.c and cap_uart.c over the
    # mock bus (no SHT3x answers, so it shows "I2C: nack") and the loopback
    # port; the resource check sees both handles closed with the app. The
    # sensor reading and its up/env members are test_peripherals_wasm.py's. @req PLG-104 @req PLG-105 @req PLG-184
    module("sensor-echo-wasm", verbs="ping"),
    module("cap-contract", kind="none",
           why="native: it runs the capability contract against the real "
               "capabilities on the device and ships no module"),
    module("calc-conformance", kind="none",
           why="native: it runs the calculator's own suite against both "
               "calculators on the device and ships no module"),
]

# What the plugin contract is, module-side. panel/components/plug/plug.h
# declares PLUG_API_ENTRY_POINTS 5 and plugin/test/test_boundaries.py is what
# keeps that number honest; this is the same five by their exported names.
ENTRY_POINTS = ["plug_init", "plug_view", "plug_event", "plug_stop", "plug_tick"]

# A plugin composed only so that tier 2 has a set to link. `--doc` renders a
# document without booting anything (see plugin/host/render/host_render.c), so
# which plugin is in the set has no effect on the layout - it only has to
# compose, which means no capabilities and no generated headers.
NEUTRAL = "calculator"


# --------------------------------------------------------------------------
# the module, built the way the plugin builds it
# --------------------------------------------------------------------------

class Refused(Exception):
    pass


def strip_comments(text):
    """CMake comments, gone before anything is tokenised.

    Not cosmetic: the plugins explain their -Wl flags in comments *inside* the
    add_custom_command, and every word of that prose otherwise arrives at
    clang as a source file. The scan is character by character because a `#`
    inside a quoted argument is not a comment."""
    out, i, n, quoted = [], 0, len(text), False
    while i < n:
        c = text[i]
        if c == '"':
            quoted = not quoted
        if c == "#" and not quoted:
            while i < n and text[i] != "\n":
                i += 1
            continue
        out.append(c)
        i += 1
    return "".join(out)


def commands(text):
    """(name, argument string) for every CMake command in a file.

    A tokeniser rather than a parser: `if`, `endif` and everything else this
    does not understand fall through as commands with names it ignores. That
    is enough because what is wanted is three of them, and being wrong about
    the rest is not a way to build the wrong module - it is a way to build
    none, which fails loudly.
    """
    out, i, n = [], 0, len(text)
    while i < n:
        m = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*\(").search(text, i)
        if not m:
            break
        j, depth, quoted = m.end(), 1, False
        while j < n and depth:
            c = text[j]
            if c == '"':
                quoted = not quoted
            elif not quoted and c == "(":
                depth += 1
            elif not quoted and c == ")":
                depth -= 1
            j += 1
        out.append((m.group(1), text[m.end():j - 1]))
        i = j
    return out


def split_args(s):
    return [a.strip('"') for a in re.findall(r'"[^"]*"|\S+', s)]


def expand(s, v):
    s = re.sub(r"\$ENV\{([A-Za-z_][A-Za-z0-9_]*)\}",
               lambda m: v.get("ENV:" + m.group(1), ""), s)
    for _ in range(4):
        new = re.sub(r"\$\{([A-Za-z_][A-Za-z0-9_]*)\}",
                     lambda m: v.get(m.group(1), ""), s)
        if new == s:
            break
        s = new
    return s


def custom_command(args, v):
    """(OUTPUT paths, [COMMAND argv...]) of one add_custom_command."""
    out, argv, argvs = [], None, []
    for tk in split_args(args):
        if tk == "OUTPUT":
            argv = out
        elif tk == "COMMAND":
            argv = []
            argvs.append(argv)
        elif tk in ("DEPENDS", "COMMENT", "VERBATIM", "MAIN_DEPENDENCY"):
            argv = None
        elif argv is not None:
            argv.append(expand(tk, v))
    return out, argvs


def build_module(pid, outdir, env):
    """Compile a plugin's module out of the plugin's own CMakeLists.txt.

    The build line for a module is wasi-sdk's clang with a page size, a stack
    size and an export list on it, and every one of those numbers was arrived
    at by something failing on a C3. Re-typing them here would put the suite
    one edit away from testing a module the panel does not ship - so the
    commands are read from the file that already carries them and run as
    written. A plugin that changes its flags changes what this compiles, which
    is the point.
    """
    d = PLUGINS / pid
    outdir.mkdir(parents=True, exist_ok=True)
    v = {"CMAKE_CURRENT_LIST_DIR": str(d),
         "CMAKE_CURRENT_BINARY_DIR": str(outdir),
         "CMAKE_COMMAND": "cmake"}
    for k, val in env.items():
        v["ENV:" + k] = val
    wasm = None
    try:
        text = fetchdep.expand_pins(d.joinpath("CMakeLists.txt").read_text(), d)
    except fetchdep.FetchError as e:
        raise Refused(f"{pid}: {e}") from None
    text = strip_comments(text)
    for name, args in commands(text):
        if name == "set":
            a = split_args(args)
            if a:
                v[a[0]] = expand(" ".join(a[1:]), v)
        elif name == "get_filename_component":
            a = split_args(args)
            if len(a) >= 3 and a[2] == "REALPATH":
                v[a[0]] = str(Path(expand(a[1], v)).resolve())
        elif name == "add_custom_command":
            out, argvs = custom_command(args, v)
            for one in argvs:
                if not one:
                    continue
                # `cmake -E make_directory` is the only cmake the plugins run,
                # and there is no cmake on a tinylab's PATH. The directory is
                # made below instead of shelling out for it.
                if Path(one[0]).name.startswith("cmake"):
                    continue
                r = subprocess.run(one, capture_output=True, text=True)
                if r.returncode != 0:
                    raise Refused(f"{pid}: {' '.join(one[:2])} ... failed\n"
                                  + r.stderr.strip())
            for o in out:
                if o.endswith(".wasm"):
                    wasm = Path(o)
    if not wasm or not wasm.exists():
        raise Refused(f"{pid}: no .wasm came out of its CMakeLists.txt. The "
                      f"suite reads the build line from there rather than "
                      f"keeping its own copy; if the plugin builds its module "
                      f"another way now, this is where that has to be taught.")
    return wasm


# What a module's build line reads out of the environment. WASM_OPT_BIN since
# PLG-64: a suite that built a module without one would be testing a module
# that never suspends, and its CMakeLists refuses by name rather than skipping
# the step quietly.
def toolchain_env():
    return {k: os.environ.get(k, "") for k in ("WASI_SDK", "WASM_OPT_BIN")}


def ships_a_module(pid):
    f = PLUGINS / pid / "CMakeLists.txt"
    return f.exists() and "--target=wasm32" in f.read_text()


# --------------------------------------------------------------------------
# the export list, read out of the file
# --------------------------------------------------------------------------

def leb(b, i):
    v, s = 0, 0
    while True:
        c = b[i]
        i += 1
        v |= (c & 0x7F) << s
        if not c & 0x80:
            return v, i
        s += 7


def wasm_exports(path):
    """Every exported name, from section 7.

    Read here rather than asked of the runtime because it is a property of the
    file: a module with a sixth plug_ export is wrong before anybody runs it,
    and a check that needed the interpreter would not be able to say so about a
    module that will not instantiate.
    """
    b = path.read_bytes()
    if b[:4] != b"\0asm":
        raise Refused(f"{path} does not start with the WebAssembly magic")
    i, out = 8, []
    while i < len(b):
        sec = b[i]
        i += 1
        size, i = leb(b, i)
        end = i + size
        if sec == 7:
            n, i = leb(b, i)
            for _ in range(n):
                ln, i = leb(b, i)
                out.append(b[i:i + ln].decode("utf-8", "replace"))
                i += ln
                i += 1                      # the export kind
                _, i = leb(b, i)            # the index
        i = end
    return out


# --------------------------------------------------------------------------
# the checks that need a screen
# --------------------------------------------------------------------------

def lumilangcheck(doc):
    r = subprocess.run(["node", "--no-warnings", str(LUMILANG.parent / "node_modules" / ".bin" / "lumilangcheck"), str(doc)],
                       capture_output=True, text=True)
    return r.returncode == 0, (r.stdout + r.stderr).strip().splitlines()


def uicheck(pid, doc, work):
    """Lay the module's document out and ask whether it can be touched.

    lumilangcheck reads the document; every rule in lumilang/TOUCH.md is about what
    layout produced, so this has to go through the real lumilang.c and a real
    LVGL. That is tier 2, and `--doc` is the entry point that renders a
    document without booting the plugin it came from - which is what makes
    this reachable for a module whose C the harness does not compose.
    """
    prefix = work / f"{pid}-tree"
    r = subprocess.run(
        [sys.executable, str(ROOT / "plugin" / "host" / "harness.py"), "render",
         NEUTRAL, "--doc", str(doc), "--size", "320x240", "--dump", str(prefix)],
        capture_output=True, text=True)
    dumps = sorted(work.glob(f"{pid}-tree-*.json"))
    if r.returncode != 0 or not dumps:
        return False, [(r.stdout + r.stderr).strip().splitlines()[-1:] or ["render failed"]][0]
    u = subprocess.run(
        [sys.executable, str(LUMILANG / "uicheck.py"),
         f"--manifest={PLUGINS / pid / 'plugin.json'}"] + [str(d) for d in dumps],
        capture_output=True, text=True)
    return u.returncode == 0, (u.stdout + u.stderr).strip().splitlines()


# --------------------------------------------------------------------------
# one module
# --------------------------------------------------------------------------

CHECKS = ["exports", "open", "lifecycle", "reopen", "determinism", "trap",
          "ram", "lumilang", "ui", "resource", "suspend", "overhead"]


def ratchet(pid, mod, record):
    """(status, notes) for the asyncify overhead ratchet, or its recording.

    Recording happens per module while the module still exists, because the
    work directory goes at the end of the run. @req PLG-65
    """
    try:
        if record:
            wasmcheck.record_overhead([(pid, mod)])
            return "rec", [f"recorded in {wasmcheck.BASELINE.name}; run "
                           f"without --record-overhead to see it held"]
        over = wasmcheck.overhead_problems(pid, mod)
    except wasmcheck.Unreadable as e:
        # One module's ratchet, not the run's. A baseline this cannot read is
        # a refusal every module would raise, and a traceback out of the first
        # one would leave the other six unchecked with no table at all.
        return "FAIL", [str(e)]
    return ("FAIL" if over else "ok"), over


def check_exports(kind, ex):
    """(status, notes) for the export list, read out of the file."""
    plugs = sorted(n for n in ex if n.startswith("plug_"))
    if kind != "contract":
        return ("ok" if not plugs else "FAIL",
                [] if not plugs else
                [f"a raw module exporting {', '.join(plugs)} is a "
                 f"half-converted plugin, not a raw module"])
    missing = [n for n in ENTRY_POINTS if n not in ex]
    extra = [n for n in plugs if n not in ENTRY_POINTS]
    notes = ([f"exports missing: {', '.join(missing)}"] if missing else []) \
        + ([f"exports named plug_ beyond the five: {', '.join(extra)}"]
           if extra else [])
    return ("ok" if not missing and not extra else "FAIL"), notes


def run_one(entry, driver, work, verbose, record=False):
    pid, kind = entry["pid"], entry["kind"]
    res = {c: "-" for c in CHECKS}
    notes = []
    if kind == "none":
        return res, notes, "n/a"

    mod = build_module(pid, work / pid, toolchain_env())
    notes.append(f"{mod.name}, {mod.stat().st_size} bytes")
    res["overhead"], more = ratchet(pid, mod, record)
    notes += more
    res["exports"], more = check_exports(kind, wasm_exports(mod))
    notes += more

    # --- the six, in the driver ------------------------------------------
    doc = work / f"{pid}.doc.json"
    argv = [str(driver), str(mod), "--kind", kind, "--doc-out", str(doc)]
    for flag in ("verbs", "probe", "trap"):
        if entry[flag]:
            argv += [f"--{flag}", entry[flag]]
    r = subprocess.run(argv, capture_output=True, text=True)
    if verbose:
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
    for line in r.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) >= 2 and parts[0] in ("ok", "FAIL", "n/a") and parts[1] in res:
            res[parts[1]] = {"ok": "ok", "FAIL": "FAIL", "n/a": "-"}[parts[0]]
            if parts[0] == "FAIL":
                notes.append(f"{parts[1]}: {parts[2] if len(parts) > 2 else ''}")
            elif parts[1] == "ram" and len(parts) > 2:
                notes.append(parts[2])

    # --- the document ----------------------------------------------------
    if kind == "contract" and doc.exists():
        good, out = lumilangcheck(doc)
        res["lumilang"] = "ok" if good else "FAIL"
        if not good:
            notes += out[-3:]
        good, out = uicheck(pid, doc, work)
        # Where a plugin ships its own LumiLang document, the screen is the
        # plugin's and uicheck gates on it. calculator-wasm's is generated at
        # build time from the *native* calculator's document, so its findings
        # are the native calculator's findings - measured on 2026-09-02, the
        # same two errors, TOUCH-3 and TOUCH-14, from both - and failing the
        # module for them would be failing the port for being faithful. They
        # are printed on every run instead, which is the same bargain
        # test_boundaries.py strikes with a declared exception: visible, not
        # silent, and not a gate on somebody else's document.
        own = list((PLUGINS / pid).glob("*.lumi.json"))
        errs = [l for l in out if l.strip().startswith("error")]
        if own:
            res["ui"] = "ok" if good else "FAIL"
        else:
            res["ui"] = "ok" if good else f"{len(errs)} err*"
        if not good:
            notes.append("uicheck findings below are not this plugin's to fix: "
                         "its document is generated from another plugin's")
            notes += errs[:3] or out[-2:]
    elif kind == "contract":
        res["lumilang"] = res["ui"] = "FAIL"
        notes.append("plug_view produced no document to check")

    verdict = "FAIL" if "FAIL" in res.values() else "pass"

    return res, notes, verdict


# --------------------------------------------------------------------------

def uncovered():
    """The first plugin this floor would silently not apply to, as a sentence.

    Three ways to fall out of it, each a line somebody has to add: shipping a
    module and not being in REGISTER, shipping a module whose build line does
    not run the reach gate - a module nothing compares with its plugin's
    import table - and shipping one whose build line does not run the asyncify
    step. All three have the same symptom, which is no symptom: a check that
    never ran.

    The third matters even though no capability declares a blocking verb yet,
    and that is exactly why. The day one does, every module already importing
    it builds un-asyncified unless its build line derives the flag; wasmcheck
    passes it, because it is a well-formed module; and on the panel
    cap_wasm_suspend() logs and the verb answers synchronously with whatever
    it has. A wrong answer behind a green build, which is the class PLG-64
    exists to close. The step is a no-op for a module that imports no blocking
    verb, so it costs those nothing but the line. @req PLG-63 @req PLG-64
    """
    registered = {e["pid"] for e in REGISTER}
    for d in sorted(PLUGINS.iterdir()):
        if not ships_a_module(d.name):
            continue
        if d.name not in registered:
            return (f"{d.name} builds a WebAssembly module and is not in "
                    f"REGISTER in {Path(__file__).name}. Add the line.")
        cmake = (d / "CMakeLists.txt").read_text()
        for step in ("asyncify", "check"):
            if "${WASM_CHECK} " + step not in cmake:
                return (f"{d.name} builds a module and its CMakeLists.txt "
                        f"does not run `wasmcheck {step}`. Add `COMMAND "
                        f"python3 ${{WASM_CHECK}} {step} ${{WASM_OUT}} "
                        f"--plugin ${{HERE}}` to the command that links it.")
    return None




def main(argv):
    want = [a for a in argv[1:] if not a.startswith("-")]
    verbose = "-v" in argv or "--verbose" in argv
    record = "--record-overhead" in argv

    gap = uncovered()
    if gap:
        print(f"FAIL {gap}")
        return 1

    entries = [e for e in REGISTER if not want or e["pid"] in want]
    if not entries:
        print(f"no plugin in the register matches {want}")
        return 2

    t0 = time.time()
    work = Path(tempfile.mkdtemp(prefix="conform-"))
    try:
        try:
            driver = harness.conform_driver()
        except harness.Refused as exc:
            # The one failure that is about the machine rather than about a
            # module, so it is reported as a refusal rather than as a table
            # full of dashes.
            print(f"refused: {exc}", file=sys.stderr)
            return 2
        print(harness.wasm_note("real"))
        rows = []
        for e in entries:
            t1 = time.time()
            try:
                res, notes, verdict = run_one(e, driver, work, verbose, record)
            except (Refused, harness.Refused) as exc:
                res, notes, verdict = {c: "-" for c in CHECKS}, [str(exc)], "FAIL"
            rows.append((e, res, notes, verdict, time.time() - t1))
    finally:
        shutil.rmtree(work, ignore_errors=True)

    head = f"{'plugin':<18}" + "".join(f"{c:<12}" for c in CHECKS) + "verdict"
    print("\n" + head)
    print("-" * len(head))
    bad = 0
    for e, res, notes, verdict, secs in rows:
        print(f"{e['pid']:<18}" + "".join(f"{res[c]:<12}" for c in CHECKS)
              + f"{verdict}  ({secs:.1f}s)")
        for n in notes:
            print(f"    {n}")
        if e["kind"] == "none":
            print(f"    {e['why']}")
        if verdict == "FAIL":
            bad += 1
    ran = sum(1 for e, *_ in rows if e["kind"] != "none")
    print(f"\n{ran} module(s) through {len(CHECKS)} checks, "
          f"{len(rows) - ran} plugin(s) with no module, "
          f"{bad} failing, {time.time() - t0:.1f}s wall clock")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
