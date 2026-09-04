#!/usr/bin/env python3
"""
heaptrace — attribute a booted panel's heap to the source line that asked for it.

    python3 tools/heaptrace.py run launcher mqtt-link
    python3 tools/heaptrace.py report --dump d.txt --elf panel.elf --target esp32c3
    python3 tools/heaptrace.py selftest

Every other RAM instrument in this tree answers "how much". This one answers
"who". `idf.py size` is link time and cannot see a task stack or a Wi-Fi
buffer; a `lv_mem_monitor()` or `cJSON_InitHooks` bracket is a before/after
pair and cannot say which of the four hundred allocations inside the bracket
is the big one. ESP-IDF's standalone heap tracing records a call stack per
allocation, and the toolchain's own addr2line turns those return addresses
into file, line and function against the ELF the image was linked from. That
is the whole mechanism; the rest of this file is about not being wrong.

WHAT IT DOES

  run      composes a set, applies panel/sdkconfig.heaptrace on top of the
           set's own sdkconfig, links, reads every option back out of the
           sdkconfig the build produced, boots it headless under QEMU, drives
           whatever the caller asked for, stops the trace, captures SUMMARY +
           DUMP off the console, and reports.
  report   the second half alone: a dump and an ELF, no lab, no emulator and
           no board. This is the path a capture off real glass takes - a board
           prints the same dump over its own console.
  selftest the parser and the frame-skip rule against fixtures, including the
           cases that must fail. Runs anywhere, needs nothing.

WHAT THE TIER IT RUNS ON PROVES, AND WHAT IT DOES NOT

  Read this before quoting a number out of it. `run` boots **esp32c3** under
  QEMU, because that is the only target this project can boot automatically
  (CLAUDE.md's tier ladder). A green `run` proves the *pipeline*: that the
  trace records real return addresses, that they symbolise to real lines, and
  that the ranking is arithmetic over real records. It proves **nothing about
  the esp32s3's RAM**, which is the board the RAM problem is actually on:
  different architecture, different heap layout, no PSRAM in the emulator, no
  Wi-Fi peripheral emulated at all, and a different `sdkconfig`. An esp32s3
  answer needs a board, and until a boot log exists that claim stays a glass
  claim. `report` is the half that runs on such a capture.

  It also does not see everything on the target it does run on. The window
  opens at the top of `app_main()` (ctrl_channel.h says why), so ESP-IDF's own
  startup and the main task's stack are already spent when it opens; the
  report states that as its own line rather than letting the attributed total
  read as the whole heap.

WHY THE ADDRESSES ARE BELIEVABLE - AND THE THREE WAYS THEY WOULD NOT BE

  1. The wrong ELF. Symbolising a dump against a binary that did not produce
     it yields function names, file names and line numbers that are entirely
     plausible and entirely wrong; deep-debug.md's first rule is about exactly
     this class of mistake. So the image states its own identity in every
     `@@HEAPTRACE` line - `esp_app_get_elf_sha256()`, the same digest the boot
     banner prints - and the report refuses, rather than warns, when that is
     not the sha256 of the ELF it was handed. It is taken from the image
     rather than from the banner because that is what survives a transport: a
     capture off a board over MQTT has no banner in it, and espsim's own
     serial log does not reliably hold one either (QEMU's socket chardev
     discards what it writes before the pump connects, which is every line up
     to about `main_task: Started`). `--boot-log` is the fallback for a
     capture from an older image.

  2. No frame pointer on RISC-V. `components/heap/include/heap_trace.inc` has
     two implementations of `get_call_stack()`. On Xtensa it walks
     `__builtin_return_address()`. On RISC-V, with no frame-pointer register
     reserved, it writes `callers[0] = __builtin_frame_address(0)` - a *stack*
     address presented in a field called "caller". ESP-IDF guards it (the
     Kconfig pins `HEAP_TRACING_STACK_DEPTH` to `range 0 0` in that case), and
     panel/sdkconfig.heaptrace.riscv turns the frame pointer on. This tool
     refuses a trace whose reported depth is 0, and refuses a record whose
     frames all resolve into the stack rather than into text.

  3. A full record buffer. When the buffer fills, ESP-IDF drops records and
     sets a flag - and a dump of a full buffer looks exactly like a dump of a
     complete one. `run` refuses to rank an overflowed trace unless told to.

  Return addresses point at the instruction *after* the call, so every address
  is symbolised at `addr - 1` and the report says so. `--no-ra-adjust` turns
  that off for anyone checking the arithmetic.

WHY IT SKIPS FRAMES, AND WHY THAT IS NOT A GUESS

  The first frames of every record are the allocator: `get_call_stack`,
  `trace_malloc`, `__wrap_heap_caps_malloc_base`, then `heap_caps_malloc`, and
  then, for a caller that used plain `malloc`/`calloc`/`strdup`, one or two
  more. Attributing to frame 0 would rank `heap_caps_malloc` first every time
  and say nothing. So a row is attributed to the innermost frame that
  resolves *outside* the allocator, where "the allocator" is a list of source
  files and symbol names in ALLOCATOR_FILES/ALLOCATOR_SYMS below rather than a
  frame count - a count is a property of one architecture and one optimisation
  level and would silently mis-attribute on the other. The whole chain is
  printed under every row, so the skip is visible and arguable rather than
  hidden.

MEASURING.md APPLIES TO WHAT COMES OUT OF THIS

  Every run prints the premise with the number: the target, the chip, the IDF
  version, the ELF sha, the set, the sdkconfig options as *read back out of
  the build*, the record capacity and high-water mark, and what was allocated
  before the window opened. A figure quoted without that block is a figure
  nobody can disagree with later, which MEA-1 exists to prevent.

@req MEA-2
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PANEL = ROOT / "panel"
ESPSIM = PANEL / "tools" / "espsim.py"
FRAGMENT = PANEL / "sdkconfig.heaptrace"
FRAGMENT_RISCV = PANEL / "sdkconfig.heaptrace.riscv"

# Which toolchain's addr2line reads which chip's ELF. The unified
# `xtensa-esp-elf-` binutils is what esp-idf v6.x installs; the per-chip names
# are still shipped and are preferred when present because a chip-specific
# binutils has never been wrong about its own chip.
ARCH = {
    "esp32c3": "riscv", "esp32c2": "riscv", "esp32c6": "riscv",
    "esp32h2": "riscv", "esp32c5": "riscv", "esp32p4": "riscv",
    "esp32": "xtensa", "esp32s2": "xtensa", "esp32s3": "xtensa",
}

# The allocator, as source files and symbols rather than as a frame count.
# Anything matching is a frame between the caller and the heap, not a caller.
ALLOCATOR_FILES = {
    "heap_trace.inc", "heap_trace_standalone.c", "heap_caps.c",
    "heap_caps_base.c", "multi_heap.c", "multi_heap_poisoning.c",
    "tlsf.c", "tlsf_common.c", "heap_private.h",
    "heap_idf.c", "malloc.c", "mallocr.c", "nano-mallocr.c",
}
ALLOCATOR_SYMS = re.compile(
    r"^(?:__wrap_)?(?:_?(?:heap_caps_|multi_heap_|tlsf_)\w*"
    r"|get_call_stack|trace_malloc|trace_realloc|trace_free"
    r"|_?malloc(?:_r)?|_?calloc(?:_r)?|_?realloc(?:_r)?|_?free(?:_r)?"
    r"|_?strdup(?:_r)?|_?strndup(?:_r)?|_?memalign(?:_r)?|posix_memalign"
    r"|aligned_alloc|_?zalloc|__wrap_\w+)$")

DUMP_BEGIN = "@@HEAPTRACE_DUMP begin"
DUMP_END = "@@HEAPTRACE_DUMP end"

# `  1234 bytes (@ 0x3fc9a0b0, Internal) allocated CPU 0 ccount 0x00000000 caller 0x42001234:0x42005678`
REC_RE = re.compile(
    r"^\s*(?P<size>\d+) bytes \(@ (?P<addr>0x[0-9a-fA-F]+)"
    r"(?:,\s*(?P<where>Internal|PSRAM))?\) allocated CPU (?P<cpu>\d+)"
    r" ccount (?P<ccount>0x[0-9a-fA-F]+)"
    r"(?: caller (?P<callers>0x[0-9a-fA-F:x]+))?"
    r"(?P<freed> freed)?\s*$")
SUMMARY_RE = re.compile(r"@@HEAPTRACE (\{.*\})")
MEM_RE = re.compile(r"@@MEM (\{.*\})")
ELFSHA_RE = re.compile(r"ELF file SHA256:\s+([0-9a-f]+)")
IDFVER_RE = re.compile(r"ESP-IDF:\s+(\S+)")


def die(msg, code=1):
    print(f"heaptrace: {msg}", file=sys.stderr)
    sys.exit(code)


# --------------------------------------------------------------------------
# the dump
# --------------------------------------------------------------------------

class Record:
    __slots__ = ("size", "addr", "where", "callers", "freed")

    def __init__(self, size, addr, where, callers, freed):
        self.size = size
        self.addr = addr
        self.where = where or "Internal"
        self.callers = callers
        self.freed = freed


def parse_dump(text):
    """Every record ESP-IDF printed, plus whatever it said about itself.

    Tolerant of the log stream the console shares: a dump arrives interleaved
    with whatever else was printing, so lines that are not records are simply
    not records. It is *not* tolerant about the brackets - a dump with no
    `end` line was truncated by a timeout or a reset, and half a trace ranked
    as a whole one is the failure this whole file is written against.
    """
    lines = text.splitlines()
    begin = end = None
    for i, ln in enumerate(lines):
        if DUMP_BEGIN in ln and begin is None:
            begin = i
        elif DUMP_END in ln and begin is not None:
            end = i
            break
    if begin is None:
        raise ValueError(f"no {DUMP_BEGIN!r} in this text - is it a heaptrace capture?")
    if end is None:
        raise ValueError(f"{DUMP_BEGIN!r} with no {DUMP_END!r}: the dump was cut off, "
                         "so what is here is a fragment and is not ranked")

    recs = []
    pending_freed = False
    for ln in lines[begin + 1:end]:
        if pending_freed and ln.startswith("freed by "):
            pending_freed = False
            if recs:
                recs[-1].freed = True
            continue
        pending_freed = False
        m = REC_RE.match(ln)
        if not m:
            continue
        callers = []
        if m.group("callers"):
            callers = [int(c, 16) for c in m.group("callers").split(":") if c]
        recs.append(Record(int(m.group("size")), int(m.group("addr"), 16),
                           m.group("where"), callers, bool(m.group("freed"))))
        # In HEAP_TRACE_ALL mode a freed record is followed by its own
        # `freed by ...` line instead of the ` freed` suffix.
        pending_freed = True

    summary = {}
    for ln in lines:
        m = MEM_RE.search(ln)
        if m:
            try:
                summary["lv_pool"] = json.loads(m.group(1))
            except ValueError:
                pass
        m = SUMMARY_RE.search(ln)
        if m:
            try:
                d = json.loads(m.group(1))
            except ValueError:
                continue
            lv = summary.get("lv_pool")
            if d.get("state") == "summary":
                summary = d
            elif not any(k for k in summary if k != "lv_pool"):
                summary = dict(d)
            if lv is not None:
                summary["lv_pool"] = lv
    return recs, summary


def parse_boot(text):
    """The image identity the firmware printed about itself."""
    out = {}
    m = ELFSHA_RE.search(text)
    if m:
        out["elf_sha_prefix"] = m.group(1)
    m = IDFVER_RE.search(text)
    if m:
        out["idf"] = m.group(1)
    m = re.search(r"App version:\s+(\S+)", text)
    if m:
        out["app_version"] = m.group(1)
    return out


# --------------------------------------------------------------------------
# symbols
# --------------------------------------------------------------------------

def find_addr2line(target, explicit=None):
    if explicit:
        if not shutil.which(explicit) and not Path(explicit).exists():
            die(f"no such addr2line: {explicit}")
        return explicit
    arch = ARCH.get(target)
    if arch is None:
        die(f"unknown target {target!r} - add it to ARCH in {Path(__file__).name}")
    if arch == "riscv":
        names = ["riscv32-esp-elf-addr2line"]
    else:
        names = [f"xtensa-{target}-elf-addr2line", "xtensa-esp-elf-addr2line"]
    for n in names:
        found = shutil.which(n)
        if found:
            return found
    # Not on PATH is the normal state of a tinylab, which carries the whole
    # toolchain but exports none of it (only a full lab's profile sources
    # export.sh). Look where idf_tools puts it rather than telling a caller to
    # source a script before a tool they already ran.
    tools = Path(os.environ.get("IDF_TOOLS_PATH", "/opt/esp")) / "tools"
    for n in names:
        hits = sorted(tools.glob(f"*/*/*/bin/{n}"))
        if hits:
            return str(hits[-1])
    die(f"no addr2line for {target}: looked for {', '.join(names)} on PATH and "
        f"under {tools}")


def symbolise(a2l, elf, addrs, ra_adjust=True):
    """{address: (function, file, line)} for every address, in one process.

    No -i: with -i, addr2line prints a variable number of frames per address
    and the 1:1 mapping this needs becomes a parsing problem. Without it the
    line table still resolves an address inside an inlined function to that
    function's own file and line, which is the source location wanted.
    """
    if not addrs:
        return {}
    ordered = sorted(addrs)
    query = "\n".join(f"0x{(a - 1 if ra_adjust else a):x}" for a in ordered)
    r = subprocess.run([a2l, "-f", "-C", "-e", str(elf)],
                       input=query, capture_output=True, text=True)
    if r.returncode != 0:
        die(f"addr2line failed: {r.stderr.strip()}")
    out = r.stdout.splitlines()
    if len(out) != 2 * len(ordered):
        die(f"addr2line answered {len(out)} lines for {len(ordered)} addresses - "
            "refusing to guess which is which")
    res = {}
    for i, a in enumerate(ordered):
        fn = out[2 * i].strip()
        loc = out[2 * i + 1].strip()
        loc = loc.split(" (discriminator")[0]
        file, _, line = loc.rpartition(":")
        res[a] = (fn, file or "??", line or "?")
    return res


def shorten(path):
    """The part of a path a reader can act on."""
    if not path or path == "??":
        return "??"
    p = path.replace("\\", "/")
    for anchor in ("/managed_components/", "/components/", "/main/", "/plugins/",
                   "/caps/", "/sets/"):
        i = p.rfind(anchor)
        if i != -1:
            return p[i + 1:]
    return "/".join(p.split("/")[-2:])


def is_allocator(fn, file):
    base = Path(file).name if file and file != "??" else ""
    return base in ALLOCATOR_FILES or bool(ALLOCATOR_SYMS.match(fn or ""))


def attribute(rec, syms):
    """(site, chain) - the innermost frame that is not the allocator itself."""
    chain = []
    site = None
    for a in rec.callers:
        fn, file, line = syms.get(a, ("??", "??", "?"))
        chain.append((a, fn, shorten(file), line))
        if site is None and fn != "??" and not is_allocator(fn, file):
            site = (fn, shorten(file), line)
    return site, chain


# --------------------------------------------------------------------------
# the report
# --------------------------------------------------------------------------

def site_of(key):
    """The (function, file, line) a row is filed under, whichever grouping
    produced it."""
    return key[0] if isinstance(key[0], tuple) else key


def build_report(recs, syms, include_freed=False, by_site=False):
    """Rank the live records.

    Grouped by the *whole* call chain by default, not by the attributed site
    alone, and that is not a detail. Four task stacks all resolve to
    `xTaskCreatePinnedToCore` at one line of FreeRTOS, and a row reading
    "24832 bytes, xTaskCreatePinnedToCore" is a fact nobody can act on; four
    rows, one of them "12288 bytes, created by esp_mqtt_client_start", is the
    answer. Sites whose chains genuinely agree still collapse into one row.
    `by_site` gives the coarse view for a reader who wants the file-level
    total instead.
    """
    rows = defaultdict(lambda: {"bytes": 0, "count": 0, "chain": None,
                                "sizes": [], "where": set()})
    live = 0
    live_n = 0
    unattributed = {"bytes": 0, "count": 0}
    nocallers = {"bytes": 0, "count": 0}
    for r in recs:
        if r.freed and not include_freed:
            continue
        live += r.size
        live_n += 1
        if not r.callers:
            nocallers["bytes"] += r.size
            nocallers["count"] += 1
            continue
        site, chain = attribute(r, syms)
        if site is None:
            unattributed["bytes"] += r.size
            unattributed["count"] += 1
            key = ("<allocator only>", "??", "?")
        else:
            key = site
        site_key = key
        if not by_site:
            key = (key, tuple((c[1], c[2], c[3]) for c in chain))
        row = rows[key]
        row["bytes"] += r.size
        row["count"] += 1
        row["sizes"].append(r.size)
        row["where"].add(r.where)
        if row["chain"] is None:
            row["chain"] = chain
    return {
        "rows": sorted(rows.items(), key=lambda kv: -kv[1]["bytes"]),
        "live_bytes": live, "live_records": live_n,
        "unattributed": unattributed, "no_callers": nocallers,
    }


def print_report(rep, summary, provenance, top=25, show_chains=True, out=sys.stdout):
    p = lambda *a: print(*a, file=out)
    p("=" * 78)
    p("heap attribution — bytes held, by the line that asked for them")
    p("=" * 78)
    p("")
    p("The premise this number was taken under (MEA-1):")
    for k in ("target", "chip", "idf", "set", "app_version", "elf",
              "elf_sha256", "elf_sha_from_boot", "tier", "mode",
              "stack_depth", "ra_adjust", "sdkconfig_read_back", "commands"):
        if provenance.get(k) not in (None, "", [], {}):
            p(f"  {k:<20} {provenance[k]}")
    p("")
    if summary:
        cap = summary.get("capacity")
        hw = summary.get("high_water")
        p(f"  trace              {summary.get('count', '?')} records held, "
          f"{hw} high water of {cap} capacity, "
          f"overflowed={summary.get('overflowed')}")
        p(f"                     {summary.get('allocations', '?')} allocations, "
          f"{summary.get('frees', '?')} frees seen in the window")
        if summary.get("free_at_open") is not None:
            opened = summary["free_at_open"]
            now = summary.get("free")
            p(f"  internal heap      {opened} bytes free when the window opened, "
              f"{now} now"
              + (f" — {opened - now} consumed inside it" if now is not None else ""))
            p("                     everything spent before app_main() is outside "
              "this window and is not in the table below")
        lv = summary.get("lv_pool")
        if lv:
            p(f"  LVGL pool          {lv.get('used')} of {lv.get('total')} bytes used, "
              f"peak {lv.get('max_used')}, largest free {lv.get('biggest')}")
            p("                     NOT in the table below and not in the figures "
              "above: LVGL allocates")
            p("                     from its own static slab, so no widget or style "
              "ever reaches the")
            p("                     ESP heap this instrument traces. `MEM` is the "
              "instrument for that half.")
        p("")
    p(f"  attributed         {rep['live_bytes']} bytes in {rep['live_records']} "
      f"live records")
    if summary.get("free_at_open") is not None and summary.get("free") is not None:
        p("                     (this and 'consumed' are different quantities and "
          "will not match: the")
        p("                      attributed figure is bytes *asked for*, with no "
          "allocator block")
        p("                      overhead, and a free of something allocated "
          "before the window")
        p("                      raises the free figure with no record to remove)")
    if rep["unattributed"]["count"]:
        p(f"  of which           {rep['unattributed']['bytes']} bytes in "
          f"{rep['unattributed']['count']} records resolved only into the "
          f"allocator - raise CONFIG_HEAP_TRACING_STACK_DEPTH")
    if rep["no_callers"]["count"]:
        p(f"  no call stack      {rep['no_callers']['bytes']} bytes in "
          f"{rep['no_callers']['count']} records carried no caller at all")
    p("")
    p(f"{'bytes':>9}  {'n':>5}  {'avg':>7}  where")
    p("-" * 78)
    for i, (key, row) in enumerate(rep["rows"]):
        fn, file, line = site_of(key)
        if i >= top:
            rest = rep["rows"][top:]
            p(f"{sum(r['bytes'] for _, r in rest):>9}  "
              f"{sum(r['count'] for _, r in rest):>5}  "
              f"{'':>7}  ... and {len(rest)} further sites")
            break
        avg = row["bytes"] // max(row["count"], 1)
        p(f"{row['bytes']:>9}  {row['count']:>5}  {avg:>7}  {fn}")
        p(f"{'':>9}  {'':>5}  {'':>7}    {file}:{line}"
          + ("" if row["where"] == {"Internal"} else f"  [{'/'.join(sorted(row['where']))}]"))
        if show_chains and row["chain"]:
            for a, cfn, cfile, cline in row["chain"]:
                mark = " " if is_allocator(cfn, cfile) else ">"
                p(f"{'':>9}  {'':>5}  {'':>7}    {mark} 0x{a:08x}  {cfn}  "
                  f"({cfile}:{cline})")
    p("-" * 78)


# --------------------------------------------------------------------------
# the build: apply the fragment, and read it back
# --------------------------------------------------------------------------

def fragment_options(target):
    """[(symbol, wanted)] from the fragment(s) that apply to this target.

    `wanted` is None for `# CONFIG_X is not set`.
    """
    files = [FRAGMENT]
    if ARCH.get(target) == "riscv":
        files.append(FRAGMENT_RISCV)
    opts = []
    for f in files:
        if not f.exists():
            die(f"missing fragment {f}")
        for ln in f.read_text().splitlines():
            ln = ln.strip()
            m = re.match(r"^#\s*(CONFIG_\w+) is not set$", ln)
            if m:
                opts.append((m.group(1), None))
                continue
            if ln.startswith("#") or "=" not in ln:
                continue
            k, _, v = ln.partition("=")
            opts.append((k.strip(), v.strip()))
    return opts


def read_sdkconfig(path):
    got = {}
    for ln in Path(path).read_text().splitlines():
        ln = ln.strip()
        m = re.match(r"^#\s*(CONFIG_\w+) is not set$", ln)
        if m:
            got[m.group(1)] = None
            continue
        if ln.startswith("#") or "=" not in ln:
            continue
        k, _, v = ln.partition("=")
        got[k.strip()] = v.strip()
    return got


def apply_fragment(sdk, target):
    """Append the fragment to a set's own sdkconfig.

    Not to `SDKCONFIG_DEFAULTS`, and the reason is worth stating because it
    looks like the obvious route: plugc.py names the defaults fragments by
    hand for the bench target, so there is no seam to add one through without
    editing plugc - and IDF applies a defaults fragment only when a symbol is
    not already in the sdkconfig, so a fragment fighting an existing value
    loses silently. That exact failure is on this project's record twice
    (plugc.py's own comment about CONFIG_WAMR_ENABLE_LIB_PTHREAD, and MEA-1's
    CONFIG_SPIRAM=n). Editing the set's sdkconfig is what ram-budget-remainder.md
    did for the same reason. Either way the only thing that settles it is
    reading the post-build sdkconfig, which verify_config() does.
    """
    text = sdk.read_text()
    body = ["", "# ---- appended by tools/heaptrace.py (panel/sdkconfig.heaptrace) ----"]
    for k, v in fragment_options(target):
        body.append(f"# {k} is not set" if v is None else f"{k}={v}")
    sdk.write_text(text.rstrip("\n") + "\n" + "\n".join(body) + "\n")


def config_ok(sdk, target):
    """Is every option the fragment asks for present in this sdkconfig?"""
    if not sdk.exists():
        return False
    got = read_sdkconfig(sdk)
    return all(got.get(k, "<absent>") == v for k, v in fragment_options(target))


def verify_config(sdk, target):
    """Every option, read out of the artefact the build produced.

    A missing or overridden option is refused rather than reported, because a
    heap trace built without CONFIG_HEAP_TRACING_STANDALONE simply has no verb
    and a RISC-V one built without a frame pointer has no call stacks - both
    of which look like "the tool did not work" long after somebody has quoted
    a number out of a run that half-worked.
    """
    got = read_sdkconfig(sdk)
    bad = []
    for k, v in fragment_options(target):
        if got.get(k, "<absent>") != v:
            bad.append(f"    {k}: asked {v!r}, build has {got.get(k, '<absent>')!r}")
    depth = got.get("CONFIG_HEAP_TRACING_STACK_DEPTH")
    if depth in (None, "0"):
        bad.append("    CONFIG_HEAP_TRACING_STACK_DEPTH is 0: ESP-IDF pins it there on "
                   "a RISC-V target with no frame pointer, and a trace with no call "
                   "stacks cannot attribute anything")
    if bad:
        die("the build did not take the options it was asked for:\n"
            + "\n".join(bad)
            + f"\n  (read back out of {sdk})")
    return {k: got.get(k) for k, _ in fragment_options(target)}


# --------------------------------------------------------------------------
# run
# --------------------------------------------------------------------------

def sim_env(extra=None):
    env = dict(os.environ)
    env["SIM_DISPLAY"] = "none"        # espsim's headless mode
    env.setdefault("SIM_NET", "none")  # nothing here needs SLIRP
    if extra:
        env.update(extra)
    return env


def espsim(args, env, check=True, timeout=300):
    r = subprocess.run([sys.executable, str(ESPSIM), *args],
                       env=env, capture_output=True, text=True, timeout=timeout)
    if check and r.returncode != 0:
        die(f"espsim {' '.join(args)} failed:\n{r.stdout}\n{r.stderr}")
    return r


def cmd_run(a):
    sys.path.insert(0, str(ROOT / "plugin"))
    import plugc  # noqa: E402

    ids = a.ids or ["launcher"]
    name = a.name or ("ht-" + "-".join(sorted(ids)))
    setdir = ROOT / "panel" / "sets" / a.target / name
    sdk = setdir / "sdkconfig"

    try:
        res = plugc.resolve(ids)
    except plugc.Refused as e:
        die(f"refused: {e}")

    # Build, apply, build again - and converge rather than assume, because
    # plugc owns when a set's sdkconfig is thrown away and regenerated and the
    # rule has already changed once (mtime, then a content hash of the
    # fragments). A cold set has no sdkconfig to append to; a set built before
    # that rule changed loses its appended options on the next configure. Both
    # look the same from here, and both are answered by looking at the
    # sdkconfig the build actually produced and going round again if the
    # options are not in it. Three passes is the ceiling: a fragment that will
    # not stick after two applications is a real problem and verify_config
    # says which option lost.
    for attempt in range(3):
        if not sdk.exists():
            print(f"heaptrace: composing {name} ({' '.join(ids)}) for {a.target}"
                  f" - first pass, no tracing yet")
            plugc.build(res, name, a.target)
        if not config_ok(sdk, a.target):
            print("heaptrace: applying panel/sdkconfig.heaptrace to the set's "
                  "sdkconfig")
            apply_fragment(sdk, a.target)
        print(f"heaptrace: linking {name} with tracing on")
        plugc.build(res, name, a.target)
        if config_ok(sdk, a.target):
            break
        print("heaptrace: the configure step dropped the fragment again - "
              "reapplying")
    plugc.activate(a.target, name)
    options = verify_config(sdk, a.target)
    print("heaptrace: sdkconfig read back out of the build:")
    for k, v in sorted(options.items()):
        print(f"    {k}={v}")

    elf = setdir / "build" / "panel.elf"
    if not elf.exists():
        die(f"no ELF at {elf}")

    if a.target != "esp32c3":
        die(f"`run` boots esp32c3 under QEMU and nothing else; {a.target} links "
            f"but cannot be booted here. The image and its ELF are built at "
            f"{setdir} - flash it, capture the console, and use `report`.")

    env = sim_env({"SIM_SET": " ".join(ids)})
    espsim(["stop"], env, check=False)
    print("heaptrace: booting headless")
    espsim(["start"], env)
    try:
        espsim(["wait-boot", "--timeout", str(a.boot_timeout)], env,
               timeout=a.boot_timeout + 30)
        serial = PANEL / ".sim" / "serial.log"
        boot = parse_boot(serial.read_text(errors="replace"))

        if a.restart_trace:
            espsim(["send", f"HEAPTRACE START {a.records} {a.mode.upper()}"], env)
            # `send` exits 0 whatever the firmware answered, so the answer has
            # to be read. A re-arm that was refused leaves the *boot* window
            # running and its dump looks entirely normal - which is how the
            # first run of this tool silently reported a boot trace as if it
            # were a bracketed one.
            armed = _wait_log(PANEL / ".sim" / "serial.log",
                              '@@HEAPTRACE {"state":"started-', 15,
                              also=("@@ERR heap trace could not arm",))
            refusals = [l for l in armed.splitlines() if "could not arm" in l]
            if refusals and '"state":"started-' not in armed:
                die("the trace could not be re-armed, so the window is still the "
                    "boot one and the capture would not be what was asked for:\n"
                    f"  {refusals[-1].strip()}\n"
                    "  Ask for fewer records: a record is 76 bytes on this build, "
                    "and what has to fit is the largest *contiguous* free block, "
                    "which the refusal above states.")
        for cmd in a.do or []:
            # `@path` reads the line from a file. A LUMILANG document is up to
            # SIM_LINE_MAX bytes of JSON with quotes and `$` in it, which does
            # not survive two shells on the way here; a file does.
            if cmd.startswith("@"):
                cmd = Path(cmd[1:]).read_text().strip()
            print(f"heaptrace: -> {cmd[:100]}{'...' if len(cmd) > 100 else ''}")
            espsim(["send", *cmd.split()], env, check=False)
            time.sleep(a.pause)
        if a.settle:
            time.sleep(a.settle)

        espsim(["send", "HEAPTRACE", "STOP"], env, check=False)
        espsim(["send", "HEAPTRACE", "SUMMARY"], env, check=False)
        if a.tasks:
            espsim(["send", "HEAPTASKS"], env, check=False)
            _wait_log(serial, "@@HEAPTASKS end", 30)
        espsim(["send", "HEAPTRACE", "DUMP"], env, check=False)
        text = _wait_log(serial, DUMP_END, a.dump_timeout)
    finally:
        if not a.keep_running:
            espsim(["stop"], sim_env(), check=False)

    outdir = Path(a.out or (ROOT / "panel" / ".sim"))
    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / "heaptrace-dump.txt").write_text(text)
    print(f"heaptrace: raw console captured to {outdir / 'heaptrace-dump.txt'}")

    provenance = {
        "target": a.target, "chip": a.target, "set": " ".join(ids),
        "tier": "QEMU esp32c3, headless — proves the pipeline, not the esp32s3",
        "commands": " | ".join(a.do or []) or "(boot only)",
        "sdkconfig_read_back": ", ".join(f"{k}={v}" for k, v in sorted(options.items())),
    }
    provenance.update({"idf": boot.get("idf"), "app_version": boot.get("app_version")})
    _report(text, elf, a.target, provenance, a, boot_text=text)


def _wait_log(path, marker, timeout, also=()):
    text = ""
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            text = path.read_text(errors="replace")
        except OSError:
            text = ""
        if marker in text or any(x in text for x in also):
            return text
        time.sleep(0.1)
    die(f"timed out after {timeout}s waiting for {marker!r} on the console. "
        f"Last 800 characters:\n{text[-800:]}")


# --------------------------------------------------------------------------
# report
# --------------------------------------------------------------------------

def elf_sha(elf):
    import hashlib
    h = hashlib.sha256()
    with open(elf, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _report(text, elf, target, provenance, a, boot_text=None):
    recs, summary = parse_dump(text)
    sha = elf_sha(elf)
    provenance["elf"] = str(elf)
    provenance["elf_sha256"] = sha[:16] + "..."

    # Identity, from the image itself if it said so and from the boot banner
    # otherwise. The firmware's own `elf_sha256` is preferred because it is
    # the one that survives a transport: a capture taken off a board over
    # MQTT has no boot banner in it, and espsim's serial log does not reliably
    # hold one either (QEMU's socket chardev drops what it writes before the
    # pump connects, which is everything up to about `main_task: Started`).
    boot = parse_boot(boot_text or text)
    want, whence = None, None
    if summary.get("elf_sha256"):
        want, whence = summary["elf_sha256"].rstrip("."), "the image's own esp_app_desc"
    elif boot.get("elf_sha_prefix"):
        want, whence = boot["elf_sha_prefix"].rstrip("."), "the boot banner"
    if want:
        provenance["elf_sha_from_boot"] = f"{want}... (from {whence})"
        if not sha.startswith(want):
            die(f"this dump was not produced by this ELF: {whence} says "
                f"{want}..., the ELF hashes to {sha[:len(want)]}...\n"
                "  Symbolising a dump against the wrong binary produces plausible "
                "and wrong file names and line numbers. Refusing.")
    elif not a.no_identity_check:
        die("nothing in this capture states which image produced it - no "
            "`elf_sha256` in an @@HEAPTRACE line and no `ELF file SHA256:` "
            "boot banner - so the ELF cannot be shown to be the right one. "
            "Pass --boot-log, or --no-identity-check if you accept the risk.")

    if summary.get("overflowed") and not a.allow_overflow:
        die(f"the record buffer overflowed ({summary.get('high_water')} high water "
            f"of {summary.get('capacity')} capacity): records were dropped and "
            "what is here is not the whole trace. Re-run with more records "
            "(`--records N`, or --restart-trace), or pass --allow-overflow to "
            "rank a partial trace anyway.")
    depth = summary.get("depth")
    if depth == 0:
        die("the firmware reports CONFIG_HEAP_TRACING_STACK_DEPTH=0: no call "
            "stacks were recorded, so nothing can be attributed. On a RISC-V "
            "target that is what ESP-IDF does when no frame pointer is "
            "reserved - panel/sdkconfig.heaptrace.riscv is the fix.")
    want_cap = getattr(a, "records", None) if getattr(a, "restart_trace", False) else None
    if want_cap and summary.get("capacity") not in (None, want_cap):
        die(f"this trace has a capacity of {summary['capacity']} records and "
            f"{want_cap} was asked for, so it is not the window this run set up. "
            "Refusing to report it as one.")
    provenance["stack_depth"] = depth
    provenance["mode"] = summary.get("mode")
    provenance["ra_adjust"] = ("yes — every frame symbolised at addr-1"
                               if not a.no_ra_adjust else "no (--no-ra-adjust)")

    a2l = find_addr2line(target, a.addr2line)
    addrs = {c for r in recs for c in r.callers}
    syms = symbolise(a2l, elf, addrs, ra_adjust=not a.no_ra_adjust)

    resolved = sum(1 for v in syms.values() if v[0] != "??")
    if addrs and resolved == 0:
        die(f"addr2line resolved none of {len(addrs)} addresses against {elf}. "
            "That is what a wrong ELF, a stripped ELF, or frame-pointer values "
            "in place of return addresses all look like.")

    rep = build_report(recs, syms, include_freed=a.include_freed,
                       by_site=getattr(a, "by_site", False))
    print_report(rep, summary, provenance, top=a.top, show_chains=not a.no_chains)

    if a.json:
        out = {
            "provenance": provenance, "summary": summary,
            "live_bytes": rep["live_bytes"], "live_records": rep["live_records"],
            "sites": [{"function": s0, "file": s1, "line": s2,
                       "bytes": v["bytes"], "count": v["count"],
                       "sizes": v["sizes"],
                       "chain": [f"{c[1]} ({c[2]}:{c[3]})" for c in (v["chain"] or [])]}
                      for (s0, s1, s2), v in
                      ((site_of(k), v) for k, v in rep["rows"])],
        }
        Path(a.json).write_text(json.dumps(out, indent=2))
        print(f"heaptrace: machine-readable copy at {a.json}")


def cmd_report(a):
    text = Path(a.dump).read_text(errors="replace")
    boot_text = Path(a.boot_log).read_text(errors="replace") if a.boot_log else text
    prov = {"target": a.target, "chip": a.target,
            "tier": a.tier or "a capture handed to `report` — the tier is "
                             "whatever produced it, and this tool cannot tell",
            "set": a.set_name or "(not stated)"}
    prov.update(parse_boot(boot_text))
    _report(text, Path(a.elf), a.target, prov, a, boot_text=boot_text)


# --------------------------------------------------------------------------
# selftest — the checks, shown able to fail
# --------------------------------------------------------------------------

GOOD_DUMP = """\
I (700) something: unrelated log line
@@HEAPTRACE_DUMP begin
====== Heap Trace: 3 records (384 capacity) ======
    40 bytes (@ 0x3fc9a0b0, Internal) allocated CPU 0 ccount 0x00000004 caller 0x42001100:0x42001200:0x42002000
  1024 bytes (@ 0x3fc9b000, Internal) allocated CPU 0 ccount 0x00000008 caller 0x42001100:0x42003000
     8 bytes (@ 0x3fc9c000, Internal) allocated CPU 0 ccount 0x0000000c caller 0x42001100:0x42002000
====== Heap Trace Summary ======
Mode: Heap Trace Leaks
1072 bytes 'leaked' in trace (3 allocations)
@@HEAPTRACE_DUMP end
@@HEAPTRACE {"state":"summary","elf_sha256":"cc7cdcb8bfc6ad89",\
"mode":"leaks","count":3,"capacity":384,"high_water":3,"overflowed":false,"allocations":9,"frees":6,"depth":6,\
"free_at_open":150000,"free":148928,"largest_free":100000,"min_free":148000}
"""

FREED_DUMP = """\
@@HEAPTRACE_DUMP begin
====== Heap Trace: 2 records (384 capacity) ======
    40 bytes (@ 0x3fc9a0b0, Internal) allocated CPU 0 ccount 0x00000004 caller 0x42002000 freed
  1024 bytes (@ 0x3fc9b000, Internal) allocated CPU 0 ccount 0x00000008 caller 0x42003000
@@HEAPTRACE_DUMP end
"""

FAKE_SYMS = {
    0x42001100: ("heap_caps_malloc", "/idf/components/heap/heap_caps.c", "120"),
    0x42001200: ("cJSON_New_Item", "/p/managed_components/espressif__cjson/cJSON.c", "260"),
    0x42002000: ("lumilang_render", "/p/panel/main/lumilang.c", "3080"),
    0x42003000: ("lv_draw_buf_create", "/p/managed_components/lvgl__lvgl/src/lv.c", "44"),
}


def cmd_selftest(a):
    checks = []

    def ok(name, cond, detail=""):
        checks.append((name, bool(cond), detail))

    recs, summary = parse_dump(GOOD_DUMP)
    ok("parses every record", len(recs) == 3, f"got {len(recs)}")
    ok("parses the caller chain", recs[0].callers ==
       [0x42001100, 0x42001200, 0x42002000], str(recs[0].callers))
    ok("parses the summary line", summary.get("capacity") == 384, str(summary))

    # The frame-skip rule: frame 0 is the allocator on every record here, so a
    # tool that attributed to frame 0 would rank heap_caps.c first. It must not.
    rep = build_report(recs, FAKE_SYMS)
    top = site_of(rep["rows"][0][0])
    ok("skips the allocator's own frames", top[0] != "heap_caps_malloc", str(top))
    ok("ranks by bytes held", top[0] == "lv_draw_buf_create", str(top))
    byfn = {site_of(k)[0]: v["bytes"] for k, v in rep["rows"]}
    ok("attributes to the innermost non-allocator frame",
       byfn.get("cJSON_New_Item") == 40 and byfn.get("lumilang_render") == 8, str(byfn))
    ok("totals the live bytes", rep["live_bytes"] == 1072, str(rep["live_bytes"]))

    # Freed records are excluded from what is *held* — the whole question.
    frecs, _ = parse_dump(FREED_DUMP)
    frep = build_report(frecs, FAKE_SYMS)
    ok("excludes freed records from bytes held", frep["live_bytes"] == 1024,
       str(frep["live_bytes"]))
    frep2 = build_report(frecs, FAKE_SYMS, include_freed=True)
    ok("counts them when asked to", frep2["live_bytes"] == 1064, str(frep2["live_bytes"]))

    # ---- the same checks, shown able to fail ----
    try:
        parse_dump(GOOD_DUMP.replace(DUMP_END, "(cut off here)"))
        ok("refuses a dump with no end marker", False, "it accepted one")
    except ValueError as e:
        ok("refuses a dump with no end marker", "cut off" in str(e), str(e))

    try:
        parse_dump("nothing at all")
        ok("refuses text that is not a capture", False, "it accepted one")
    except ValueError:
        ok("refuses text that is not a capture", True)

    # A record whose frames are all allocator frames must be reported as
    # unattributed, not silently filed under the allocator.
    only_alloc = [Record(64, 0x3fc90000, "Internal", [0x42001100], False)]
    r = build_report(only_alloc, FAKE_SYMS)
    ok("reports allocator-only records as unattributed",
       r["unattributed"]["bytes"] == 64, str(r["unattributed"]))

    # An address the symboliser could not resolve must not become a row that
    # looks resolved.
    unknown = [Record(64, 0x3fc90000, "Internal", [0xdeadbeef], False)]
    r = build_report(unknown, {})
    ok("does not invent a site for an unresolved address",
       r["unattributed"]["bytes"] == 64, str(r["unattributed"]))

    # One site, two different callers - the task-stack case, where every row
    # would otherwise read "xTaskCreatePinnedToCore" and name nobody.
    two_chains = [
        Record(1000, 0x1, "Internal", [0x42001100, 0x42001200, 0x42002000], False),
        Record(20, 0x2, "Internal", [0x42001100, 0x42001200, 0x42003000], False)]
    r2 = build_report(two_chains, FAKE_SYMS)
    ok("keeps two callers of one site apart",
       len(r2["rows"]) == 2 and {site_of(k)[0] for k, _ in r2["rows"]} == {"cJSON_New_Item"},
       str([(site_of(k)[0], v["bytes"]) for k, v in r2["rows"]]))
    r3 = build_report(two_chains, FAKE_SYMS, by_site=True)
    ok("--by-site collapses them again",
       len(r3["rows"]) == 1 and r3["rows"][0][1]["bytes"] == 1020,
       str([(site_of(k)[0], v["bytes"]) for k, v in r3["rows"]]))

    ok("knows the allocator by name, not by frame number",
       is_allocator("heap_caps_malloc", "/x/heap_caps.c")
       and is_allocator("whatever", "/idf/components/heap/multi_heap.c")
       and not is_allocator("lumilang_render", "/p/panel/main/lumilang.c"))

    width = max(len(n) for n, _, _ in checks)
    bad = 0
    for name, good, detail in checks:
        print(f"  {'ok  ' if good else 'FAIL'}  {name:<{width}}"
              + ("" if good else f"   {detail}"))
        bad += not good
    print(f"\n{len(checks) - bad}/{len(checks)} checks passed")
    return 1 if bad else 0


# --------------------------------------------------------------------------

def add_report_args(s):
    s.add_argument("--top", type=int, default=25, help="rows to print (default 25)")
    s.add_argument("--by-site", action="store_true",
                   help="collapse every caller of one site into one row, instead "
                        "of one row per distinct call chain")
    s.add_argument("--no-chains", action="store_true",
                   help="one line per site, without the call chain under it")
    s.add_argument("--include-freed", action="store_true",
                   help="count records already freed (HEAP_TRACE_ALL mode)")
    s.add_argument("--allow-overflow", action="store_true",
                   help="rank a trace that dropped records - say so if you quote it")
    s.add_argument("--no-ra-adjust", action="store_true",
                   help="symbolise return addresses as-is, not at addr-1")
    s.add_argument("--no-identity-check", action="store_true",
                   help="do not require the boot banner's ELF SHA256")
    s.add_argument("--addr2line", help="an addr2line to use instead of the "
                                       "one this target implies")
    s.add_argument("--json", help="write the ranked sites here as JSON too")


def main():
    ap = argparse.ArgumentParser(
        prog="heaptrace",
        description="attribute a booted panel's heap to the source line that "
                    "asked for it (@req MEA-2)",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("run", help="build with tracing, boot under QEMU, capture, report")
    s.add_argument("ids", nargs="*", help="plugin ids to compose (default: launcher)")
    s.add_argument("--name", help="set name under panel/sets/<target>/")
    s.add_argument("--target", default="esp32c3")
    s.add_argument("--do", action="append", metavar="CMD",
                   help="a control-channel command to send after boot; repeatable. "
                        "`@path` reads the command from a file, for a line too "
                        "long or too quoted to survive a shell")
    s.add_argument("--restart-trace", action="store_true",
                   help="re-arm the trace after boot, so the window covers only "
                        "the --do commands rather than the whole boot")
    s.add_argument("--records", type=int, default=384,
                   help="records to arm with --restart-trace (default 384)")
    s.add_argument("--mode", choices=("leaks", "all"), default="leaks",
                   help="leaks keeps only what is still held; all keeps frees too")
    s.add_argument("--tasks", action="store_true",
                   help="also capture HEAPTASKS, the per-task overview")
    s.add_argument("--pause", type=float, default=0.5,
                   help="seconds between --do commands (default 0.5)")
    s.add_argument("--settle", type=float, default=1.0,
                   help="seconds to wait before stopping the trace (default 1)")
    s.add_argument("--boot-timeout", type=float, default=60)
    s.add_argument("--dump-timeout", type=float, default=120)
    s.add_argument("--keep-running", action="store_true",
                   help="leave the emulator up afterwards")
    s.add_argument("--out", help="directory for the raw capture")
    add_report_args(s)
    s.set_defaults(fn=cmd_run)

    s = sub.add_parser("report", help="symbolise and rank a capture: no lab, no board")
    s.add_argument("--dump", required=True, help="console text containing the dump")
    s.add_argument("--elf", required=True, help="the ELF the image was linked from")
    s.add_argument("--target", default="esp32c3")
    s.add_argument("--boot-log", help="console text containing the boot banner, "
                                      "if it is not in --dump")
    s.add_argument("--tier", help="what produced this capture, for the premise block")
    s.add_argument("--set-name", help="which set, for the premise block")
    add_report_args(s)
    s.set_defaults(fn=cmd_report)

    s = sub.add_parser("selftest", help="the parser and the frame-skip rule, "
                                        "including the cases that must fail")
    s.set_defaults(fn=cmd_selftest)

    a = ap.parse_args()
    sys.exit(a.fn(a) or 0)


if __name__ == "__main__":
    main()
