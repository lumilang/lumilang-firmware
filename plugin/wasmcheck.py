#!/usr/bin/env python3
# @req PLG-63
# @req PLG-62
"""
Refuse a module whose memory can grow, or whose reach nobody declared.

What a module may take: memory
------------------------------
Every module the panel hosts is linked to one fixed memory: as many pages as
its data and stack need and not one more, with the maximum equal to the
initial so that memory.grow has nothing to grow into. That is what lets WAMR
shrink the memory it allocates from the module's declared 64 KiB page down to
the bytes the module actually addresses (wasm_loader.c, "shrunk memory":
exported __heap_base and __data_end, and no memory.size or memory.grow
anywhere in the code), and it is the difference between a calculator costing
90,244 bytes while open and 25,120. cap_wasm.c has the measurements.

The loader does that silently and falls back silently: a module that grows,
or that forgot the exports, simply gets its whole first page and costs 64 KiB
more than its neighbour. This runs after wasm-ld and turns that silence into
a build error, so the number a plugin's runtime_bounds claims is the number
the runtime will allocate.

What is checked, in the order a reviewer would ask:
  - one memory, defined here and not imported, with a maximum that equals
    its initial size;
  - __heap_base, __data_end and __stack_pointer exported, which is how the
    runtime finds where the stack and the data end and how cap_wasm finds
    the bounds it holds the stack pointer to;
  - no memory.grow and no memory.size in the code, because WAMR refuses
    to shrink a module that so much as asks how big it is.

The code section is decoded here rather than handed to llvm-objdump: the one
in wasi-sdk 27 crashes on a stripped 145-byte module (getWasmSymbolValue on a
symbol table it does not have), and a scan for the two opcode bytes without
decoding would mistake the 0x40 inside an i32.const for a memory.grow. The
decoder knows the MVP, sign extension, non-trapping float conversion, bulk
memory and reference types, which is everything clang emits for wasm32 at
-Os; an opcode it does not know refuses the module by offset rather than
guessing, so a future extension shows up as a loud build error and a one-line
addition here, never as a module that quietly got its 64 KiB.

What a module may call: reach
-----------------------------

A module's import section is not a claim about its reach, it *is* its reach,
and until now nothing compared it with anything. The import a module declares
is one `__attribute__((import_name("...")))` in a source file: no #include,
so plugin/test/test_boundaries.py cannot see it - that check reasons about
header ownership, and this is not a header. No manifest entry, so the
resolver never sees the ask. wasm-ld does not object, because an attributed
import is a declared import.

So a module can ask for a name its own plugin never publishes, and what
happens next depends on what else is in the image: cap_wasm_host() REPLACES
the published table rather than composing one, so another plugin's shim can
be the thing that answers. That is reach acquired without anybody declaring
it, and a green build either way.

Hence the rule: every name a module imports is one its own plugin's shim
publishes, and every name that shim publishes is one the module imports.
`cap_wasm_text` is outside it - see ALWAYS. Which capabilities a hosted
plugin may declare in the first place is a different question and is #482's;
this refuses the undeclared, not the undecided.

One thing here is not a refusal, and the file says so rather than leaving a
reader to find out: `asyncify` REWRITES its input in place, because the
argument that rewrite needs is derived from the same two declarations `check`
already reads - what a module imports, and which of those verbs their
publisher marked as waiting (PLG-64). Keeping the derivation beside the
declarations is why it is here; that it also runs wasm-opt is the part that
makes this file no longer side-effect-free.

    wasmcheck.py check MODULE.wasm --plugin plugin/plugins/<id>
    wasmcheck.py asyncify MODULE.wasm --plugin plugin/plugins/<id>
    wasmcheck.py selftest
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections import deque
from functools import lru_cache
from pathlib import Path


def leb(buf, i):
    """Unsigned LEB128 at buf[i]; returns (value, next index)."""
    v = 0
    shift = 0
    while True:
        b = buf[i]
        i += 1
        v |= (b & 0x7F) << shift
        if not b & 0x80:
            return v, i
        shift += 7


def sections(buf):
    if buf[:8] != b"\0asm\x01\0\0\0":
        raise SystemExit("not a wasm module")
    i = 8
    while i < len(buf):
        sid = buf[i]
        size, i = leb(buf, i + 1)
        yield sid, buf[i:i + size]
        i += size


def wname(body, i):
    """(name, next index) for a length-prefixed name."""
    ln, i = leb(body, i)
    return body[i:i + ln].decode("utf-8", "replace"), i + ln


def limits(body, i):
    """((initial, maximum or None), next index) for a limits record."""
    flags = body[i]
    lo, i = leb(body, i + 1)
    hi = None
    if flags & 1:
        hi, i = leb(body, i)
    return (lo, hi), i


def memories(body):
    n, i = leb(body, 0)
    out = []
    for _ in range(n):
        lim, i = limits(body, i)
        out.append(lim)
    return out


def imports(body):
    """(module, name, kind) for every entry in section 2.

    The whole vector is walked rather than stopped at the first memory,
    because the function entries are the module's reach.
    """
    n, i = leb(body, 0)
    out = []
    for _ in range(n):
        mod, i = wname(body, i)
        name, i = wname(body, i)
        kind = body[i]
        i += 1
        if kind == 0:            # function: type index
            _, i = leb(body, i)
        elif kind == 1:          # table: reftype then limits
            _, i = limits(body, i + 1)
        elif kind == 2:          # memory: limits
            _, i = limits(body, i)
        elif kind == 3:          # global: valtype, mut
            i += 2
        out.append((mod, name, kind))
    return out


def exports(body):
    """(every exported name, {name: index} for the exported functions).

    The index is the function index space's: imported functions first, then
    the module's own.
    """
    n, i = leb(body, 0)
    names, funcs = set(), {}
    for _ in range(n):
        name, i = wname(body, i)
        names.add(name)
        kind = body[i]
        i += 1
        idx, i = leb(body, i)
        if kind == 0:
            funcs[name] = idx
    return names, funcs


def sleb_skip(buf, i):
    while buf[i] & 0x80:
        i += 1
    return i + 1


# Immediates per opcode, as a small language: L = one LEB, S = one signed
# LEB (same bytes to skip), B = one raw byte, 4/8 = that many raw bytes,
# T = branch table (vector of LEBs then one more), V = a vector of value
# types (typed select). Everything not listed has no immediates.
IMM = {
    0x02: "S", 0x03: "S", 0x04: "S",                  # block loop if: blocktype
    0x0C: "L", 0x0D: "L", 0x0E: "T",                  # br br_if br_table
    0x10: "L", 0x11: "LL",                            # call call_indirect
    0x1C: "V",                                        # select t*
    0x20: "L", 0x21: "L", 0x22: "L", 0x23: "L", 0x24: "L",
    0x25: "L", 0x26: "L",                             # table.get/set
    0x3F: "B", 0x40: "B",                             # memory.size/grow
    0x41: "S", 0x42: "S", 0x43: "4", 0x44: "8",
    0xD0: "B", 0xD2: "L",                             # ref.null ref.func
}
for _op in range(0x28, 0x3F):                         # loads and stores: memarg
    IMM[_op] = "LL"

# The 0xFC prefix: sub-opcode -> immediates.
IMM_FC = {0: "", 1: "", 2: "", 3: "", 4: "", 5: "", 6: "", 7: "",
          8: "LB", 9: "L", 10: "BB", 11: "B",
          12: "LL", 13: "L", 14: "LL", 15: "L", 16: "L", 17: "L"}


def skip_imm(buf, i, spec):
    for c in spec:
        if c in "LS":
            i = sleb_skip(buf, i)
        elif c == "B":
            i += 1
        elif c == "4":
            i += 4
        elif c == "8":
            i += 8
        elif c == "T":
            n, i = leb(buf, i)
            for _ in range(n + 1):
                _, i = leb(buf, i)
        elif c == "V":
            n, i = leb(buf, i)
            i += n
    return i


def record_op(body, i, op, fn, used):
    """What one instruction says about the function it is in: (next index,
    whether its immediates were consumed here)."""
    if op == 0x3F:
        used.add("memory.size")
    elif op == 0x40:
        used.add("memory.grow")
    elif op == 0x11:                     # call_indirect: may reach anything
        fn["indirect"] = True
    elif op in (0x10, 0x23):             # call <funcidx> / global.get <idx>
        v, i = leb(body, i)
        fn["calls" if op == 0x10 else "reads"].add(v)
        return i, True
    return i, False


def scan_code(body):
    """(memory ops used, a record_op record per function, problem). @req PLG-65"""
    used, bodies = set(), []
    n, i = leb(body, 0)
    for _ in range(n):
        size, i = leb(body, i)
        end = i + size
        nlocals, i = leb(body, i)
        for _ in range(nlocals):
            _, i = leb(body, i)
            i += 1
        bodies.append(fn := {"calls": set(), "reads": set(),
                             "indirect": False, "bytes": size})
        while i < end:
            op, i = body[i], i + 1
            i, done = record_op(body, i, op, fn, used)
            if done:
                continue
            if op == 0xFC:
                sub, i = leb(body, i)
                if sub not in IMM_FC:
                    return None, None, f"unknown 0xFC {sub} at offset {i}"
                i = skip_imm(body, i, IMM_FC[sub])
            elif op in (0xFD, 0xFE):
                return None, None, (f"opcode 0x{op:02X} at offset {i}; SIMD "
                                    "and atomics this decoder does not know")
            elif op > 0xD2 or (0xC5 <= op < 0xD0) or 0x1D <= op < 0x20 \
                    or 0x12 <= op < 0x1A or 0x27 == op or 0x06 <= op < 0x0B:
                return None, None, f"unknown opcode 0x{op:02X} at code offset {i}"
            else:
                i = skip_imm(body, i, IMM.get(op, ""))
        if i != end:
            return None, None, f"body misdecoded, ended at {i} not {end}"
    return used, bodies, None


# ------------------------------------------------------------------- reach --
#
# The tree the reach half reads: plugin/caps/*/capability.json and
# plugin/plugins/*/plugin.json for the `wasm_header` PLG-62 added - a
# capability and a library plugin can each publish one, see providers() - and
# the plugin's own directory for its shim. Only the caps root is a constant:
# the plugins root is derived from it by plugins_beside(), so overriding one
# in a fixture overrides both.
CAPS = Path(__file__).resolve().parent / "caps"

# cap_wasm.h: "the runtime adds `cap_wasm_text` so that a verb has a way in. A
# test counting a module's imports should expect that one on top of what the
# manifest declares." This is that test, and this is that one.
ALWAYS = {"cap_wasm_text"}

# CAP_WASM_MAX_HOSTS itself. Read out of cap_wasm.h rather than repeated as a
# second number here: a copy of the ceiling that has to be kept in step by
# hand is exactly the class of bug this file exists to catch everywhere else.
@lru_cache(maxsize=None)
def max_hosts(caps=CAPS):
    """CAP_WASM_MAX_HOSTS, read out of cap_wasm.h under `caps` - the same
    root cap_hosts() reads capabilities from, so a fixture tree that
    substitutes its own capabilities substitutes its own ceiling too rather
    than silently checking against the real tree's. Cached: the header
    cannot change within one run, and this is read once per module checked."""
    path = Path(caps) / "cap_wasm" / "include" / "cap_wasm.h"
    m = re.search(r"#\s*define\s+CAP_WASM_MAX_HOSTS\s+(\d+)",
                 uncomment(path.read_text()))
    if not m:
        raise Unreadable(f"{path} defines no CAP_WASM_MAX_HOSTS, and that is "
                         f"the number a table's size is checked against")
    return int(m.group(1))

# The module every import must come from. WAMR registers the table under
# `env`; an import from anywhere else is a module built against a runtime
# this is not.
ENV = "env"

# The three globals wasmcheck has always insisted on, named once because both
# the memory rule and the selftest's fixtures want the same list.
AUX = ("__heap_base", "__data_end", "__stack_pointer")

# A shim's table, in the two forms cap_wasm.h allows - its own named entries,
# and one line per capability, that line being the CAP_<X>_WASM_HOSTS macro
# the capability publishes beside its own header and names in its
# capability.json `wasm_header` (PLG-62):
#
#     static const cap_wasm_host_t HOSTS[] = {
#         { "plug_refresh", CAP_WASM_HOST_S, (void *) h_refresh },
#         CAP_TIME_WASM_HOSTS,
#     };
#
# Its body is entries and macros and nothing else, so the patterns are
# anchored on that shape rather than on any capability's spelling.
#
# tools/csource.py is the tree's one C comment stripper (CI-10) and cannot be
# used here: it blanks string literals too, and the names this extracts are
# string literals. It is replaced by spaces per line rather than per match so
# that a comment cannot join a macro's continuation to the line after it.
TABLE = re.compile(r"cap_wasm_host_t\s+\w+\s*\[\s*\]\s*=\s*\{(.*?)\}\s*;", re.S)
ENTRY = re.compile(r'\{\s*"([A-Za-z_]\w*)"\s*,([^{}]*)\}')
MACRO = re.compile(r"\bCAP_[A-Z0-9_]+_WASM_HOSTS\b")
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)

# The flag a cap_wasm_host_t entry's shape carries to say the verb waits, and
# the only thing anywhere that says so. cap_wasm.h's own comment is the
# argument; what matters here is that it is read off the entry itself, so
# there is no list that can come to disagree with the table. Absent - which is
# how every entry in the tree is written - means the verb answers now.
# @req PLG-64
BLOCKS = "CAP_WASM_BLOCKS"


def entries(text):
    """[(name, blocks)] for every { "name", KIND, fn } in a table body."""
    return [(m.group(1), BLOCKS in m.group(2)) for m in ENTRY.finditer(text)]


def names_of(pairs):
    return [n for n, _ in pairs]


def uncomment(text):
    """C comments blanked, every newline kept where it was."""
    return COMMENT.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


class Unreadable(Exception):
    """Something this cannot parse. Refuses the module; never passes it."""


def manifest(path, *want):
    """A plugin.json or capability.json, with the fields this reads present.

    A malformed one is refused in this file's own words. It would otherwise
    leave a CMake custom command as a Python traceback, which is a refusal
    nobody can act on - and the rule this file states is that a shape it
    cannot read refuses the module *with an explanation*.
    """
    try:
        m = json.loads(path.read_text())
    except (OSError, ValueError) as e:
        raise Unreadable(f"{path}: {e}") from None
    for k in want:
        if not isinstance(m.get(k), str):
            raise Unreadable(f"{path} has no `{k}`, which this needs to say "
                             f"whose reach it is talking about")
    return m


def plugins_beside(caps):
    """The plugins root that belongs with this caps root.

    Derived rather than passed, and that is what keeps the selftest hermetic.
    Every entry point here already takes `caps` so a fixture tree can
    substitute its own capabilities; if the plugins root did not follow it,
    a fixture run would go on reading the REAL plugin/plugins/ and a
    capability published there would leak into tests that are supposed to see
    only what the fixture built. In the tree the two are siblings
    (plugin/caps, plugin/plugins), and in a fixture directory that has no
    plugins/ at all the glob simply finds nothing - which is the right answer
    for a fixture that declared no plugin-published bridge.
    """
    return Path(caps).parent / "plugins"


def providers(caps=CAPS, plugins=None):
    """[(capability name, include dir, wasm_header)] for everything in the
    tree that publishes a module-facing header.

    Two kinds of provider, one contract. A capability declares `wasm_header`
    beside `header` in its capability.json; a LIBRARY PLUGIN declares it in
    the same place inside its `provides` entry, because plugin.json is where
    a plugin says what capability it provides and nothing else could say it.
    `https.json` is the first of the second kind: it is composed from
    cap_https and json-stream and so cannot live under caps/, but a module
    needs it for exactly the call cap_https's own bridge cannot serve - a
    reply too large for any fixed buffer (PLG-19, #459).

    Scanning only caps/ - which this did until 2026-09-13 - meant a plugin
    could publish a bridge that nothing derived asyncify flags from, so a
    blocking verb would silently not be instrumented. PLG-65 would then
    refuse the module at build time, which fails closed, but names the wrong
    cause. @req PLG-62
    """
    out = []
    plugins = plugins_beside(caps) if plugins is None else Path(plugins)
    for man in sorted(Path(caps).glob("*/capability.json")):
        c = manifest(man, "name")
        if c.get("wasm_header"):
            out.append((c["name"], man.parent / "include", c["wasm_header"]))
    for man in sorted(plugins.glob("*/plugin.json")):
        try:
            p = json.loads(man.read_text())
        except (OSError, ValueError) as e:
            raise Unreadable(f"{man}: {e}") from None
        for prov in p.get("provides") or []:
            if isinstance(prov, dict) and prov.get("wasm_header"):
                if not isinstance(prov.get("cap"), str):
                    raise Unreadable(f"{man} provides an entry with a "
                                     f"wasm_header and no `cap`, so nothing "
                                     f"can say whose reach it is")
                out.append((prov["cap"], man.parent / "include",
                            prov["wasm_header"]))
    return out


def cap_hosts(caps=CAPS, plugins=None):
    """macro name -> (capability, [import names]), over every provider that
    publishes a module-facing header.

    The provider names its own header; the macro is read out of that header
    rather than out of a list here, so a capability that adds a verb adds it
    in one place.
    """
    out = {}
    for name, incdir, wh in providers(caps, plugins):
        h = incdir / wh
        if not h.exists():
            raise Unreadable(f"`{name}` names {wh} as its wasm_header and "
                             f"{h} does not exist")
        text = uncomment(h.read_text())
        found = False
        for m in re.finditer(r"#\s*define\s+(CAP_[A-Z0-9_]+_WASM_HOSTS)\b"
                             r"((?:[^\n\\]|\\\n|\\[^\n])*)", text):
            if m.group(1) in out:
                raise Unreadable(f"{m.group(1)} is defined by `{name}` "
                                 f"and by `{out[m.group(1)][0]}`; a shim's "
                                 f"one line would then grant two capabilities "
                                 f"and name neither")
            out[m.group(1)] = (name, entries(m.group(2)))
            found = True
        if not found:
            raise Unreadable(f"{h} defines no CAP_..._WASM_HOSTS macro, so "
                             f"nothing can say what `{name}` grants a "
                             f"module")
    return out


def shim_table(plugdir):
    """(names, macros) the plugin's own sources publish; ([], []) if it
    publishes no table at all, which is a plugin whose module imports nothing
    beyond ALWAYS.

    Every .c in the plugin is scanned rather than one named file: which source
    is the shim and which is the module is the CMakeLists' business, and a
    module source cannot carry a table anyway - it cannot include cap_wasm.h.
    Two tables in one plugin is refused rather than merged, because "what can
    a module reach" would then have two answers, which is the same objection
    cap_wasm_host() makes to registering twice.
    """
    found = []
    for src in sorted(Path(plugdir).glob("*.c")):
        text = src.read_text()
        if "cap_wasm_host_t" not in text:
            continue
        for body in TABLE.findall(uncomment(text)):
            found.append((src, body))
    if not found:
        return [], []
    if len(found) > 1:
        raise Unreadable("publishes " + str(len(found)) + " import tables ("
                         + ", ".join(str(s.name) for s, _ in found)
                         + "); a module reaches one table, so there is one")
    src, body = found[0]
    names = entries(body)
    macros = MACRO.findall(body)
    rest = MACRO.sub("", ENTRY.sub("", body)).replace(",", "").strip()
    if rest:
        raise Unreadable(f"{src.name}'s import table has something in it this "
                         f"cannot read: {rest[:60]!r}. An entry is "
                         f'{{ "name", KIND, fn }} and a capability is one '
                         f"CAP_..._WASM_HOSTS line; a table assembled any "
                         f"other way is reach nothing here can account for")
    return names, macros


def published_by(plugdir, pid, macros):
    """(names published, {capability: its names}, names declared blocking).

    The macros are resolved here, so a table naming one no capability defines
    refuses the module - the name would otherwise be attributed to nobody and
    the rules below would report it as reach from nowhere, which is a true
    statement about the wrong thing.

    The blocking set is read off the entries themselves, wherever they were
    written: a capability's own in its `wasm_header`, a plugin's own in its
    shim. Both are cap_wasm_host_t entries and the fourth field is the
    declaration in both, which is the point of putting it there. @req PLG-64
    """
    own, refs = shim_table(plugdir)
    published, from_caps = set(names_of(own)), {}
    blocking = {n for n, b in own if b}
    for m in refs:
        if m not in macros:
            known = ", ".join(sorted(macros)) or "none"
            raise Unreadable(
                f"{pid}'s import table names {m} and no capability defines "
                f"it. A capability publishes its macro in the header its "
                f"capability.json calls `wasm_header`; the ones that do "
                f"today are {known}")
        cap, pairs = macros[m]
        names = names_of(pairs)
        from_caps.setdefault(cap, []).extend(names)
        published |= set(names)
        blocking |= {n for n, b in pairs if b}
    return published, from_caps, blocking


def declared(plugdirs, macros):
    """(id, capabilities required, names published, {capability: its names},
    names declared blocking) for the plugins one module was built from.

    Several, when plugc.py's `bundle` put several into one module: they share
    one `env`, so what the module may reach is the union of what its members
    ask for and the union of what their tables publish.
    """
    ids, required, published, from_caps, blocking = [], set(), set(), {}, set()
    for d in plugdirs:
        man = Path(d) / "plugin.json"
        if not man.exists():
            raise Unreadable(f"{man} does not exist; --plugin wants the "
                             f"directory of a plugin this module is built from")
        p = manifest(man, "id")
        ids.append(p["id"])
        for r in p.get("requires", []):
            if not isinstance(r, dict) or not isinstance(r.get("cap"), str):
                raise Unreadable(f"{man}: every `requires` entry is an object "
                                 f"with a `cap`; got {r!r}")
            required.add(r["cap"])
        more, here, waits = published_by(d, p["id"], macros)
        published |= more
        blocking |= waits
        for cap, names in here.items():
            from_caps.setdefault(cap, []).extend(names)
    return "+".join(ids), required, published, from_caps, blocking


def _ceiling_warning(pid, published, from_caps, caps):
    """[] or one warning: `published` over CAP_WASM_MAX_HOSTS, naming the
    count, the plugin's own share, each contributing capability's, and by
    how much the total is over. Split out of reach() so that function's own
    branching stays legible - this is the one check in it that only warns.
    """
    ceiling = max_hosts(caps)
    if len(published) <= ceiling:
        return []
    cap_owned = {n for names in from_caps.values() for n in names}
    own = len(published - cap_owned)
    counts = sorted(((cap, len(set(names))) for cap, names in from_caps.items()),
                    key=lambda kv: -kv[1])
    by_cap = ", ".join(f"{count} from `{cap}`" for cap, count in counts)
    # A warning and not a problem: cap_wasm_host() no longer sizes a fixed
    # array against CAP_WASM_MAX_HOSTS, so there is nothing left for a
    # refusal here to protect - see cap_wasm.h. What stays is the same
    # informational value, at the tier that runs before any board.
    return [
        f"{pid}'s import table publishes {len(published)} entries "
        f"({own} its own" + (f", {by_cap}" if by_cap else "") + "), "
        f"over CAP_WASM_MAX_HOSTS ({ceiling}) by "
        f"{len(published) - ceiling}. Not refused - cap_wasm_host() "
        f"allocates its table to fit rather than a fixed size - but a "
        f"table this size is worth a second look: drop a capability "
        f"this module does not need, or split it into two plugins."]


def reach(plugdirs, imported, caps=CAPS):
    """What the module asks for against what its plugin publishes.

    `plugdirs` is one plugin directory, or several: plugc.py's `bundle` links
    N plugins into one module with one `env`, so for a bundle both sides of
    the comparison are the union over its members and the rules below are
    unchanged. A standalone module is that with one member.

    `imported` is the set of names from the module's own import section.
    Returns (problems, warnings, summary): `problems` refuses the build,
    `warnings` does not - see the CAP_WASM_MAX_HOSTS check below for the one
    thing in this file that only warns.
    """
    macros = cap_hosts(caps)
    owner = {n: cap for cap, pairs in macros.values() for n in names_of(pairs)}
    pid, required, published, from_caps, _ = declared(plugdirs, macros)

    problems = []
    warnings = []
    for cap in sorted(from_caps):
        if cap not in required:
            problems.append(
                f"its import table grants `{cap}` ({', '.join(from_caps[cap])})"
                f" and {pid}'s manifest does not require it. A capability "
                f"a module can call is a capability the plugin asked for, "
                f'where the resolver sees it: add {{ "cap": "{cap}" }} to '
                f"`requires`.")

    for name in sorted(imported - published - ALWAYS):
        who = owner.get(name)
        if who:
            problems.append(
                f"imports `{name}`, which belongs to the `{who}` capability "
                f"and which nothing in {pid} publishes. It would resolve "
                f"only against whatever other plugin's table registered last, "
                f'which is reach by accident: add {{ "cap": "{who}" }} to '
                f"`requires` and its CAP_..._WASM_HOSTS line to the table.")
        else:
            problems.append(
                f"imports `{name}` and nothing publishes it. A module built "
                f"against a name its host's table does not carry does not "
                f"degrade, it fails to instantiate (PLG-12) - so this is a "
                f"build error here rather than a blank screen on a panel.")

    for name in sorted(published - imported):
        problems.append(
            f"is granted `{name}` and does not import it. The table is the "
            f"permission model, so an entry no module calls is reach nobody "
            f"meant to renew; drop it from {pid}'s table.")

    warnings += _ceiling_warning(pid, published, from_caps, caps)

    n = len(imported)
    detail = ", ".join(f"{len(v)} from `{k}`" for k, v in sorted(from_caps.items()))
    return problems, warnings, (f"{n} import(s), all published by {pid}"
                                + (f" ({detail})" if detail else ""))


# -------------------------------------------------------------------- check --

class Module:
    """One decoded module, as the rules below read it."""

    def __init__(self):
        self.mems, self.names, self.used = [], set(), set()
        self.imps, self.problems = [], []
        self.exported, self.bodies = {}, []
        self.elem_segments = 0


def decode(buf):
    """What the file says, and whatever could not be decoded on the way."""
    m = Module()
    for sid, body in sections(buf):
        if sid == 2:
            m.imps = imports(body)
        elif sid == 5:
            m.mems = memories(body)
        elif sid == 7:
            m.names, m.exported = exports(body)
        elif sid == 9:
            m.elem_segments, _ = leb(body, 0)
        elif sid == 10:
            m.used, m.bodies, err = scan_code(body)
            if err:
                m.problems.append(f"code could not be decoded: {err}")
                m.used, m.bodies = set(), []
    return m


def memory_problems(mems, names, used):
    """The three memory rules, against one decoded module."""
    problems = []
    if len(mems) != 1:
        problems.append(f"defines {len(mems)} memories; exactly one is expected")
    else:
        lo, hi = mems[0]
        if hi is None:
            problems.append(f"memory has no maximum (initial {lo} page(s)); "
                            "link with -Wl,--max-memory equal to --initial-memory")
        elif hi != lo:
            problems.append(f"memory may grow from {lo} to {hi} pages; "
                            "the maximum must equal the initial size")
    for want in AUX:
        if want not in names:
            problems.append(f"does not export {want}; add -Wl,--export={want}")
    for op in sorted(used):
        problems.append(f"uses {op}; the runtime will not shrink a memory "
                        "the module can measure or grow")
    return problems


def table_problems(elem_segments):
    """This tree's WAMR is built with WASM_BUILD_REF_TYPES=0
    (tools/wasmsim/wamr-reftypes.sh, PLG-12) and refuses to load any module
    whose table is populated by an element segment - checked directly: a
    plain, MVP-encoded active segment still fails with "the module uses
    reference types feature which is disabled in the runtime," regardless of
    how legally it is encoded. A module gets one the moment any function's
    address is taken anywhere in it - an internal function pointer, not just
    an import - which a plain compile+link does not flag; only a real open
    against this runtime did, until now. Caught here instead, at build time,
    a wasi-sdk/clang bump or an edit that stops eliminating that address-of
    (issue #588's -flto dependency) fails loud in CI rather than silently on
    a device."""
    if elem_segments:
        return [f"populates {elem_segments} table element segment(s); this "
                f"project's WAMR (WASM_BUILD_REF_TYPES=0) refuses to load "
                f"any module carrying one - eliminate whatever function's "
                f"address is being taken (often fixed by giving the "
                f"compiler enough to prove the call site never varies, e.g. "
                f"-flto across the translation units involved)"]
    return []


# The four things a WebAssembly import can be. A host publishes functions;
# everything else on this list is a way for a module to be handed state the
# import table cannot describe, so each is named rather than skipped.
KINDS = {0: "function", 1: "table", 2: "memory", 3: "global"}


def imported_names(imps):
    """(problems, function names) — the import section before anyone asks
    what it may contain.

    A memory, a table, a global, or a function from an import module other
    than `env` is wrong whatever the plugin declares, so all four are
    answered here rather than in reach(). Only the `env` functions go on to
    be compared with the table, because they are the only thing a table can
    publish."""
    problems, named = [], set()
    for mod, name, kind in imps:
        if kind == 2:
            problems.append("imports its memory; a hosted module owns one")
        elif kind != 0:
            problems.append(
                f"imports the {KINDS.get(kind, kind)} `{mod}.{name}`; "
                f"cap_wasm_host() publishes functions and nothing else, so "
                f"this is reach no table could have granted and no reader of "
                f"the table would see")
        elif mod != ENV:
            problems.append(f"imports `{name}` from `{mod}`; the host "
                            f"registers its table under `{ENV}`")
        else:
            named.add(name)
    return problems, named


# ----------------------------------------------------------------- PLG-65 --
#
# HOW AN INSTRUMENTED FUNCTION IS RECOGNISED, with no name section to read.
# Asyncify instruments a function by making it consult a global holding its
# state, and which global that is varies per module - so it is not guessed.
# `asyncify_get_state` is an export the pass always adds and its whole body is
# one `global.get`; read that, and the state global is known exactly. A
# function that reads it is instrumented, and one that does not is not.
#
# Everything else here - why the bytes rather than the build's own record of
# what it passed, and which misconfigurations this refuses - is
# requirements/PLG-65.md. @req PLG-65
ASYNCIFY_EXPORTS = ("asyncify_start_unwind", "asyncify_stop_unwind",
                    "asyncify_start_rewind", "asyncify_stop_rewind",
                    "asyncify_get_state")


def asyncify_state(m, fns):
    """(the global index asyncify keeps its state in, or None with a reason).

    Every caller wants the same three things in the same order - how many
    function imports there are, whether the module carries the pass's exports,
    and which global holds the state - so they are asked once, here.
    """
    missing = [e for e in ASYNCIFY_EXPORTS if e not in m.exported]
    if missing:
        return None, (f"exports no {', '.join(missing)}"
                      + (", so it was built without `wasm-opt --asyncify`"
                         if len(missing) == len(ASYNCIFY_EXPORTS) else
                         ", though it carries the rest of the pass's exports"))
    n_imp = len(fns)
    idx = m.exported.get("asyncify_get_state")
    if idx is None or idx < n_imp or idx - n_imp >= len(m.bodies):
        return None, "exports asyncify_get_state as something that is not one " \
                     "of its own functions"
    reads = m.bodies[idx - n_imp]["reads"]
    if len(reads) != 1:
        return None, (f"asyncify_get_state reads {len(reads)} global(s); it is "
                      f"supposed to read exactly the one holding the state, so "
                      f"this module was not produced by `wasm-opt --asyncify` "
                      f"and nothing here can say which global to look for")
    return next(iter(reads)), None


INDIRECTLY = object()   # "in the set by calling indirectly", not a function


def reaches_blocking(m, n_imp, blocking_idx):
    """{function index: the path from it to a blocking import}, over every
    defined function that can reach one.

    Breadth-first from the imports outwards over reversed call edges, so the
    path each function is reported with is a shortest one - the least amount
    of chain a reader has to hold to see why their function is in the set.
    """
    callers = {}
    for f, fn in enumerate(m.bodies):
        for tgt in fn["calls"]:
            callers.setdefault(tgt, set()).add(f + n_imp)
    paths = {}
    queue = deque((i, [i]) for i in sorted(blocking_idx))
    while queue:
        idx, path = queue.popleft()
        for c in sorted(callers.get(idx, ())):
            if c not in paths:
                paths[c] = [c] + path
                queue.append((c, paths[c]))
    # A function that calls indirectly may reach anything, which is the
    # assumption default asyncify makes and `ignore-indirect` removes. It is
    # in the set for a different reason, so it is marked rather than given a
    # path it has not got.
    for f, fn in enumerate(m.bodies):
        if fn["indirect"] and f + n_imp not in paths:
            paths[f + n_imp] = [f + n_imp, INDIRECTLY]
    return paths


def imported_funcs(m):
    """(module, name) for every imported FUNCTION, in order.

    The function index space starts with these, so the order is the index and
    the whole list is needed - including imports from a module other than
    `env`, which imported_names() drops. It refuses those separately; this has
    to be able to count them.
    """
    return [(mod, n) for mod, n, k in m.imps if k == 0]


def named(m, fns, idx):
    """An index a reader can act on: the export name if it has one, the
    import it is otherwise, or the index."""
    for name, i in m.exported.items():
        if i == idx:
            return f"`{name}` (function #{idx})"
    if idx < len(fns):
        return f"the import `{fns[idx][1]}`"
    return f"function #{idx}"


WRONG_ANSWER = ("Neither traps; the module returns a wrong answer. The build "
                "derives the scope itself (PLG-64), so a module reaching this "
                "was rewritten by something else.")


def uninstrumented(m, fns, idx, path):
    """One function that was not instrumented to suspend, as a sentence.

    Two sentences, because the two ways to get here are different mistakes and
    a reader can only act on the one they made. A path ending in the sentinel
    reached the set by calling indirectly rather than by calling the import.
    """
    who = named(m, fns, idx)
    if path[-1] is INDIRECTLY:
        return (f"{who} calls indirectly and was not instrumented to suspend. "
                f"asyncify instruments every `call_indirect` caller, because "
                f"an indirect call may reach anything; only "
                f"`asyncify-ignore-indirect` removes that. " + WRONG_ANSWER)
    how = " -> ".join(named(m, fns, p) for p in path)
    return (f"{who} reaches a verb that waits and was not instrumented to "
            f"suspend: {how}. asyncify was given a scope that does not cover "
            f"its callers - an `asyncify-onlylist` naming the blocking "
            f"function and not the functions that call it. " + WRONG_ANSWER)


def built_to_suspend(m, waits):
    """The PLG-65 rules, against one decoded module and the blocking verbs it
    imports. [] when it imports none, which is every module in the tree."""
    if not waits:
        return []
    fns = imported_funcs(m)
    g, why = asyncify_state(m, fns)
    if g is None:
        return [f"imports {', '.join('`' + w + '`' for w in waits)}, which "
                f"{'waits' if len(waits) == 1 else 'wait'}, and {why}. It "
                f"cannot suspend: the verb would answer synchronously with "
                f"whatever it had (PLG-64)."]
    blocking_idx = {i for i, (mod, n) in enumerate(fns)
                    if mod == ENV and n in waits}
    reach = sorted(reaches_blocking(m, len(fns), blocking_idx).items())
    out = [(idx, path) for idx, path in reach
           if g not in m.bodies[idx - len(fns)]["reads"]]
    bad = [uninstrumented(m, fns, idx, path) for idx, path in out[:4]]
    if len(out) > 4:
        bad.append(f"and {len(out) - 4} more function(s) in the same state. "
                   f"Four are named because a list nobody reads to the end is "
                   f"a list, not a finding.")
    return bad


# ------------------------------------------------------------ the ratchet --
#
# What asyncify costs is decided by how much of the module it instrumented,
# and inlining can raise that without the source changing: the scope the build
# derives can be exactly right while the compiler folds the module into the
# one function on the blocking path. research/asyncify-cost.md measured what
# that does. Nobody can see it, so it is measured, baselined, and a rise is
# refused - complexcheck.py's contract, applied to instrumented bytes.
# @req PLG-65
BASELINE = Path(__file__).resolve().parent / "asyncify-baseline.json"


def overhead(module):
    """(instrumented bytes, code bytes) for one built module.

    The five functions the asyncify pass itself adds are excluded from both
    halves: they are a fixed cost of asyncifying at all, so counting them
    would move the number when Binaryen changes rather than when a plugin does.
    """
    m = decode(Path(module).read_bytes())
    if m.problems:
        raise Unreadable("; ".join(m.problems))
    code = sum(b["bytes"] for b in m.bodies)
    fns = imported_funcs(m)
    g, _ = asyncify_state(m, fns)
    if g is None:
        return 0, code
    own = {m.exported[e] - len(fns) for e in ASYNCIFY_EXPORTS}
    mine = [b for i, b in enumerate(m.bodies) if i not in own]
    return (sum(b["bytes"] for b in mine if g in b["reads"]),
            sum(b["bytes"] for b in mine))


def baseline():
    """What the last `record` measured, or a refusal.

    A missing file and an unreadable one are both refusals rather than an
    empty dict, which is complexcheck.py's rule and matters more here: every
    module but one measures zero, so an empty baseline would hold six of seven
    modules to nothing and say it passed. A gate that disappears when its own
    state file is corrupt is the failure this whole change exists to refuse.
    """
    if not BASELINE.exists():
        raise Unreadable(f"no baseline at {BASELINE.name}. `record` writes "
                         f"one; until it does, nothing here can say whether a "
                         f"module's asyncify overhead has grown")
    try:
        return json.loads(BASELINE.read_text())
    except (OSError, ValueError) as e:
        raise Unreadable(f"{BASELINE.name} cannot be read ({e}), so the "
                         f"ratchet has nothing to hold modules to") from None


def overhead_problems(pid, module):
    """The ratchet, for one module. [] when it has not got worse."""
    inst, code = overhead(module)
    now = inst / code if code else 0.0
    was = baseline().get(pid)
    if was is not None and not (isinstance(was, dict)
                                and {"instrumented_bytes", "code_bytes"} <= set(was)):
        raise Unreadable(f"{BASELINE.name}'s entry for {pid} is {was!r}, and "
                         f"an entry is an object with instrumented_bytes and "
                         f"code_bytes. A hand-edit or a merge left this file "
                         f"in a shape nothing can compare against")
    if was is None:
        return [f"{pid}: {inst} of {code} code byte(s) ({now:.1%}) are "
                f"instrumented for asyncify and {BASELINE.name} has no entry "
                f"for it. A module whose overhead nobody wrote down cannot be "
                f"seen to grow - including one at zero, which is how a module "
                f"that starts suspending later gets noticed. `record` it."]
    before = was["instrumented_bytes"] / was["code_bytes"] if was["code_bytes"] else 0.0
    if inst > was["instrumented_bytes"] and now <= before:
        # The fraction holds while the module grows in step, and the bytes and
        # the per-call interpreter cost grow with it. The ratio is what catches
        # scoped collapsing into bare; this is what catches it creeping.
        return [f"{pid}: {inst} code byte(s) are instrumented for asyncify, "
                f"against {was['instrumented_bytes']} recorded. The share of "
                f"the module did not rise, so this is more asyncified code "
                f"rather than a wider scope - each byte of it is interpreter "
                f"cost on every call (research/asyncify-cost.md). `record` it "
                f"with a reason if the module genuinely grew."]
    if now <= before:
        return []
    return [f"{pid}: {now:.1%} of its code is instrumented for asyncify, "
            f"against {before:.1%} recorded ({inst}/{code} bytes, was "
            f"{was['instrumented_bytes']}/{was['code_bytes']}). Nothing in "
            f"the scope the build derives can do that - inlining can, by "
            f"folding code into a function that is on the blocking path, "
            f"which is how scoped overhead becomes bare overhead with no "
            f"source change (research/asyncify-cost.md). Either a helper "
            f"wants __attribute__((noinline)), or say why in the pull request "
            f"and `record` it."]


def record_overhead(pairs):
    """Rewrite the baseline for (plugin id, built module) pairs, keeping what
    it already says about modules not measured this time. One owner for the
    file's shape, because the conformance suite records it too - it is the
    only thing that builds every module."""
    rec = baseline() if BASELINE.exists() else {}
    written = 0
    for pid, module in pairs:
        inst, code = overhead(module)
        rec[pid] = {"instrumented_bytes": inst, "code_bytes": code}
        written += 1
    BASELINE.write_text(json.dumps(dict(sorted(rec.items())), indent=2) + "\n")
    return written


def cmd_overhead(a):
    if len(a.module) != len(a.plugin_id):
        print(f"wasmcheck: {len(a.module)} --module and {len(a.plugin_id)} "
              f"--plugin-id; they pair up in order, so a mismatch would "
              f"measure the shorter list and report the longer one",
              file=sys.stderr)
        return 2
    if a.record:
        print(f"wrote {BASELINE.name}: "
              f"{record_overhead(zip(a.plugin_id, a.module))} module(s)")
        return 0
    bad = []
    for pid, module in zip(a.plugin_id, a.module):
        bad += overhead_problems(pid, module)
    for b in bad:
        print(f"  - {b}", file=sys.stderr)
    if bad:
        return 1
    print(f"wasmcheck overhead: {len(a.module)} module(s), none worse")
    return 0


def check(module, plugdirs, caps=CAPS):
    """(problems, warnings, summary) for one module. No output, no exit.

    `problems` is what refuses the build; `warnings` is printed but never
    refuses it - today that is only the CAP_WASM_MAX_HOSTS check inside
    reach(). The summary is only ever printed on an empty `problems`, so it
    may assume what an empty list has already established.
    """
    m = decode(Path(module).read_bytes())
    problems = list(m.problems)
    warnings = []
    more, imported = imported_names(m.imps)
    problems += more + memory_problems(m.mems, m.names, m.used)
    problems += table_problems(m.elem_segments)
    try:
        more, more_warn, said = reach(plugdirs, imported, caps)
        problems += more + built_to_suspend(m, blocking_imports(plugdirs,
                                                                imported, caps))
        warnings += more_warn
    except Unreadable as e:
        problems += [str(e)]
        said = ""
    if problems:
        return problems, warnings, ""
    return [], warnings, (f"one fixed memory of {m.mems[0][0]} page(s), aux "
                          f"globals exported, no memory.grow; {said}")


# ----------------------------------------------------------------- asyncify --
#
# A module may not block, and asyncify is how one suspends instead: #486,
# measured in research/asyncify-cost.md. What that costs is decided by one
# argument to wasm-opt, and the whole of PLG-64 is that no plugin author ever
# writes it.
#
# WHY THE BUILD DERIVES IT. The author declares nothing, because there is
# nothing for them to declare: which verbs wait is the capability author's
# knowledge, written on the verb (cap_wasm_host_t's fourth field), and which
# of those this module reaches is in the module's own import section. Both
# halves are already here, so the argument is a fact about the build rather
# than a line somebody keeps in step.
#
# WHY `asyncify-imports` AND NEVER `asyncify-onlylist`. Two reasons, and the
# first one alone settles it:
#
#   - every module in this tree links -Wl,--strip-all, so there is no name
#     section for an onlylist to match. wasm-opt answers "warning: Asyncify
#     onlylist contained a non-existing function name: ..." and EXITS 0. The
#     scope silently becomes empty, the module is instrumented nowhere, and
#     it ships returning a wrong answer with a green build behind it.
#   - an onlylist is a list of the CALLERS, so writing one means writing the
#     transitive caller set by hand; naming only the blocking function
#     mis-scopes it and fails exactly the same silent way.
#     `asyncify-imports` names the imports and lets wasm-opt derive the
#     callers, which is the same information from the side nobody can get
#     wrong.
#
# WHY NOT `asyncify-ignore-indirect`. Because it is the third silent failure:
# with it, a blocking call reached through a function pointer suspends zero
# times, no trap and no log, and the module returns a wrong number
# (measured in research/asyncify-cost.md). The default is right - asyncify
# assumes any call_indirect may unwind and
# instruments its caller, and a genuinely indirect blocking call then suspends
# correctly. It is not passed here and PLG-65's gate refuses a module built
# as if it had been.
#
# The scope argument is not an optimisation. Unscoped, asyncify instruments
# every transitive caller of every import, which for a plugin module is most
# of it: 3.5x the module's code and +117% interpreter time on every call,
# against ~0 for both when the scope is right.
#
# @req PLG-64


def wasm_opt():
    """The wasm-opt this build uses, or a refusal naming what is missing."""
    # WASM_OPT_BIN and not WASM_OPT, which Binaryen's own documentation uses:
    # tools/wasmsim/wasmsim.py already reads WASM_OPT and means an
    # optimisation flag by it. PLAB-23 has what that cost to find out.
    exe = os.environ.get("WASM_OPT_BIN") or shutil.which("wasm-opt")
    if not exe or not Path(exe).exists():
        raise Unreadable(
            "wasmcheck: this module imports a verb its capability declared "
            "blocking, so it has to be asyncified, and there is no wasm-opt "
            "to do it with. Set WASM_OPT_BIN to a Binaryen wasm-opt; a lab "
            "and a CI runner both carry one (PLAB-23). Building it without "
            "one would produce a module that loads, passes every check here, "
            "boots, and returns a wrong answer, so this refuses instead.")
    return exe


def blocking_imports(plugdirs, imported, caps=CAPS):
    """The names in `imported` whose publisher declared them blocking.

    Both halves of the derivation in one place, and the only place either is
    read: what waits comes off the table entry, what this module reaches comes
    off its import section. Neither is a list anybody wrote down.
    """
    _, _, _, _, blocking = declared(plugdirs, cap_hosts(caps))
    return sorted(imported & blocking)


def asyncify(module, plugdirs, caps=CAPS):
    """Rewrite `module` in place so its blocking imports can suspend it.

    Returns what was done, as a sentence, and raises Unreadable on a refusal -
    the same exception `check` already raises, because plugc.py's bundle path
    calls both and catches one thing. A library function that called
    SystemExit would take the composer down mid-bundle instead of producing
    its own refusal.
    """
    m = decode(Path(module).read_bytes())
    if m.problems:
        raise Unreadable("; ".join(m.problems))
    more, imported = imported_names(m.imps)
    if more:
        # Left to `check`, which runs next on the same file and says it
        # better. Nothing here can be derived from a module this malformed.
        return "not asyncified: the import section is refused by check"
    try:
        waits = blocking_imports(plugdirs, imported, caps)
    except Unreadable:
        # A declaration this cannot read is a refusal, and `check` - which runs
        # next on the same file - makes it in its own words, with the name of
        # the file and what was wrong with it. Making it twice, here, would
        # only change which of the two the reader sees first.
        return "not asyncified: the declarations are refused by check"
    if not waits:
        return "no blocking import; not asyncified"

    out = Path(module).with_suffix(".asyncify.wasm")
    argv = [wasm_opt(), "--asyncify",
            "--pass-arg=asyncify-imports@"
            + ",".join(f"{ENV}.{n}" for n in waits),
            "-o", str(out), str(module)]
    r = subprocess.run(argv, capture_output=True, text=True)
    # wasm-opt reports a scope it could not resolve as a WARNING and exits 0
    # (the onlylist trap above). This form cannot hit that - an import name
    # either is in the section or the module does not import it - but a
    # warning here would still mean the scope is not what was asked for, so
    # it is a refusal rather than a line nobody reads.
    if r.returncode != 0 or "warning" in r.stderr.lower():
        out.unlink(missing_ok=True)
        raise Unreadable(f"wasm-opt refused to asyncify {Path(module).name}:\n"
                         "  " + " ".join(argv) + "\n  "
                         + (r.stderr or r.stdout).strip().replace("\n", "\n  "))
    before = Path(module).stat().st_size
    out.replace(module)
    after = Path(module).stat().st_size
    return (f"asyncified for {', '.join(waits)}: {before} -> {after} bytes "
            f"(+{after - before})")


def cmd_asyncify(a):
    print(f"wasmcheck: {a.module}: {asyncify(a.module, a.plugin)}")
    return 0


def cmd_check(a):
    problems, warnings, summary = check(a.module, a.plugin)
    for w in warnings:
        print(f"wasmcheck: {a.module}: warning: {w}", file=sys.stderr)
    if problems:
        print(f"wasmcheck: {a.module}", file=sys.stderr)
        for p in problems:
            print(f"  - {p}", file=sys.stderr)
        return 1
    print(f"wasmcheck: {a.module}: {summary}")
    return 0


# ----------------------------------------------------------------- selftest --
#
# A gate is worth what it refuses, so each rule above is broken here and the
# break is confirmed caught - the discipline tools/benchcheck.py states and
# tools/treecheck.py and tools/hazardcheck.py repeat. It runs on scratch
# fixtures rather than on the tree: a selftest that needed the six real
# modules would need wasi-sdk to say anything, and a check nobody can run
# without a toolchain is a check nobody runs.
#
# The modules are assembled byte by byte here rather than compiled, and that
# is deliberate twice over. It keeps the selftest hermetic, and it is the only
# way to hand this decoder inputs clang will not emit - an import from a
# module other than `env`, a memory that grows - which are exactly the ones
# worth proving it refuses. The six shipped modules are compiled by wasi-sdk
# and run through `check` on every build and in CI (`harness.py conform`), so
# the real inputs are covered there.


def _u(n):
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def _vec(items):
    return _u(len(items)) + b"".join(items)


def _name(s):
    return _u(len(s.encode())) + s.encode()


def _sec(sid, payload):
    return bytes([sid]) + _u(len(payload)) + payload


END = b"\x0b"                                       # an empty function body
GROW = b"\x41\x00\x40\x00\x1a\x0b"                  # i32.const 0; memory.grow


def _wasm(path, imps=(), env=ENV, mem=(1, 1), exps=AUX, code=END,
          import_mem=False, import_global=False):
    """A structurally valid module with the sections `check` reads."""
    parts = [_sec(1, _vec([b"\x60\x00\x00"]))]      # one type: () -> ()
    imps = [_name(env) + _name(n) + b"\x00" + _u(0) for n in imps]
    if import_mem:
        imps.append(_name(env) + _name("memory") + b"\x02\x01" + _u(1) + _u(1))
    if import_global:
        imps.append(_name(env) + _name("borrowed") + b"\x03\x7f\x00")
    if imps:
        parts.append(_sec(2, _vec(imps)))
    parts.append(_sec(3, _vec([_u(0)])))            # one function, type 0
    if mem is not None:
        lo, hi = mem
        lim = b"\x01" + _u(lo) + _u(hi) if hi is not None else b"\x00" + _u(lo)
        parts.append(_sec(5, _vec([lim])))
    parts.append(_sec(6, _vec([b"\x7f\x01\x41\x00\x0b"] * 3)))   # three globals
    parts.append(_sec(7, _vec([_name(e) + b"\x03" + _u(i)
                               for i, e in enumerate(exps)])))
    body = _u(0) + code
    parts.append(_sec(10, _vec([_u(len(body)) + body])))
    path.write_bytes(b"\0asm\x01\0\0\0" + b"".join(parts))
    return path


# Deliberately not the real tree's CAP_WASM_MAX_HOSTS - see _fixtures().
FIXTURE_MAX_HOSTS = 8

CAP_JSON = """{
  "capability": 1, "name": "fake", "version": "1.0.0",
  "component": "cap_fake", "header": "cap_fake.h",
  "wasm_header": "cap_fake_wasm.h",
  "summary": "a scratch capability", "requires": [], "exposes": []
}
"""

CAP_H = """#pragma once
/* what `fake` grants a module */
#define CAP_FAKE_WASM_HOSTS                                    \\
    { "cap_fake_now",  CAP_WASM_HOST_I,   (void *) fake_now }, \\
    { "cap_fake_text", CAP_WASM_HOST_BUF, (void *) fake_text }
"""

SHIM = """#include "cap_wasm.h"
static const cap_wasm_host_t HOSTS[] = {
%s};
"""


# PLG-65's fixtures. Assembled byte by byte for the reason the memory ones
# are: what has to be handed to this decoder is a module `wasm-opt` will not
# produce on request - one instrumented in the wrong places - and the only way
# to get one is to write it. The shapes below are the two silent
# misconfigurations, reduced to the smallest module that has them.
#
# One import (`env.probe_wait`), four globals - the three aux ones every
# module exports plus asyncify's state at index 3 - and whatever functions a
# case asks for. Function index 0 is the import; the module's own start at 1.
GET_STATE = b"\x23\x03\x0b"                 # global.get 3; end
CHECKS_STATE = b"\x23\x03\x1a\x10\x00\x0b"  # global.get 3; drop; call 0; end
CALLS_BLIND = b"\x10\x00\x0b"               # call 0; end - never reads it
INDIRECT = b"\x41\x00\x11\x00\x00\x0b"     # i32.const 0; call_indirect
CALLS_2 = b"\x10\x02\x0b"                   # call 2; end - one frame further up
TWO_GLOBALS = b"\x23\x03\x1a\x23\x00\x1a\x0b"  # reads two: unidentifiable


def _suspendmod(path, funcs, exports, imports=("probe_wait",), aux=True):
    """A module with one import, four globals, and the bodies given.

    `funcs` are code bodies in index order starting at function 1; `exports`
    maps a name to a function index. The asyncify exports a case wants are
    named in `exports` like any other - a module with none of them is how the
    third failure (no --asyncify at all) is written.
    """
    parts = [_sec(1, _vec([b"\x60\x00\x00"]))]
    parts.append(_sec(2, _vec([_name(ENV) + _name(n) + b"\x00" + _u(0)
                               for n in imports])))
    parts.append(_sec(3, _vec([_u(0)] * len(funcs))))
    parts.append(_sec(5, _vec([b"\x01" + _u(1) + _u(1)])))
    parts.append(_sec(6, _vec([b"\x7f\x01\x41\x00\x0b"] * 4)))
    ex = [_name(e) + b"\x03" + _u(i) for i, e in enumerate(AUX)] if aux else []
    ex += [_name(n) + b"\x00" + _u(i) for n, i in sorted(exports.items())]
    parts.append(_sec(7, _vec(ex)))
    parts.append(_sec(10, _vec([_u(len(_u(0) + b)) + _u(0) + b for b in funcs])))
    path.write_bytes(b"\0asm\x01\0\0\0" + b"".join(parts))
    return path


def _async_exports(state_idx):
    """The five asyncify exports, all pointed at `state_idx`. Only
    asyncify_get_state's body is ever decoded; the other four have to exist
    and nothing reads them."""
    return {e: state_idx for e in ASYNCIFY_EXPORTS}


def _suspend_checks(d):
    """(name, passed) for the PLG-65 rules. Every case is the same module with
    one thing changed, and each break is confirmed caught."""
    caps, plug = _fixtures(d / "suspend", CAP_JSON, CAP_H)
    _plugin(plug, '    { "probe_wait", CAP_WASM_HOST_SI | CAP_WASM_BLOCKS, '
                  '(void *) h },\n')
    out = []

    def case(name, mod, want):
        problems = _problems(mod, plug, caps)
        out.append((name, any(want in p for p in problems) if want
                    else not problems))

    # 1 = asyncify_get_state, 2 = a function that calls the blocking import.
    good = _suspendmod(d / "s-good.wasm", [GET_STATE, CHECKS_STATE],
                       dict(_async_exports(1), probe_hello=2))
    case("an instrumented caller of a blocking verb passes", good, None)

    case("a caller that never reads the state global is caught",
         _suspendmod(d / "s-onlylist.wasm", [GET_STATE, CALLS_BLIND],
                     dict(_async_exports(1), probe_hello=2)),
         "reaches a verb that waits and was not instrumented")

    # The caller's caller: an onlylist naming one level and not the next. The
    # want is the whole chain, because a report naming only the function that
    # is wrong leaves the reader to find out why it is in the set at all.
    case("an uninstrumented caller two frames up is caught, with the path",
         _suspendmod(d / "s-deep.wasm", [GET_STATE, CHECKS_STATE, CALLS_2],
                     dict(_async_exports(1), probe_hello=3)),
         "function #2 -> the import `probe_wait`")

    case("a call_indirect that reads no state global is caught",
         _suspendmod(d / "s-indirect.wasm", [GET_STATE, CHECKS_STATE, INDIRECT],
                     dict(_async_exports(1), probe_hello=2, dispatch=3)),
         "call_indirect")

    case("a module with no asyncify exports at all is caught",
         _suspendmod(d / "s-none.wasm", [CALLS_BLIND], {"probe_hello": 1}),
         "built without `wasm-opt --asyncify`")

    # Four of the five is a different mistake from none of them, and saying
    # "built without --asyncify" about it would send the reader the wrong way.
    four = dict(_async_exports(1), probe_hello=2)
    del four["asyncify_stop_rewind"]
    case("a module missing one asyncify export says which, not that there are none",
         _suspendmod(d / "s-four.wasm", [GET_STATE, CHECKS_STATE], four),
         "though it carries the rest of the pass's exports")

    case("an asyncify_get_state this cannot read refuses the module",
         _suspendmod(d / "s-murky.wasm", [TWO_GLOBALS, CHECKS_STATE],
                     dict(_async_exports(1), probe_hello=2)),
         "supposed to read exactly the one holding the state")

    # The ratchet measures the same modules the rules above refuse, so its
    # cases are here rather than in a suite of their own: what it must not do
    # is count asyncify's own five functions, because those are a fixed cost
    # of the transform and would move the number when Binaryen changes.
    inst, code = overhead(good)
    out.append(("the ratchet counts an instrumented caller", inst > 0))
    whole = sum(b["bytes"] for b in decode(good.read_bytes()).bodies)
    out.append(("the ratchet counts asyncify's own functions in neither half",
                inst < whole and code < whole))
    plain = _suspendmod(d / "s-plain.wasm", [CALLS_BLIND], {"probe_hello": 1})
    out.append(("a module that was never asyncified measures zero",
                overhead(plain) == (0, decode(plain.read_bytes()).bodies[0]["bytes"])))

    # And the case that keeps this from applying to the whole tree: a module
    # importing a verb nobody declared blocking needs none of it.
    _plugin(plug, '    { "probe_wait", CAP_WASM_HOST_SI, (void *) h },\n')
    case("a module importing only verbs that answer now needs no asyncify",
         _suspendmod(d / "s-sync.wasm", [CALLS_BLIND], {"probe_hello": 1}),
         None)
    return out


def _fixtures(d, cap_json=CAP_JSON, cap_h=CAP_H):
    """A scratch tree: one capability that publishes a module-facing table,
    and one plugin directory whose shim and manifest each check rewrites.

    The two texts are parameters so that a check can break the capability
    half as easily as the plugin half - a capability that names a header it
    does not have, or defines no macro, is a refusal like any other.
    """
    cap = d / "caps" / "cap_fake" / "include"
    cap.mkdir(parents=True)
    (cap.parent / "capability.json").write_text(cap_json)
    if cap_h is not None:
        (cap / "cap_fake_wasm.h").write_text(cap_h)
    (d / "plug").mkdir()
    # A fixture-only CAP_WASM_MAX_HOSTS, deliberately not the real tree's:
    # proves max_hosts(caps) actually reads under `caps` rather than always
    # the real cap_wasm.h, the same way every other rule here is checked
    # against a scratch capability rather than the real ones.
    wasm_inc = d / "caps" / "cap_wasm" / "include"
    wasm_inc.mkdir(parents=True)
    (wasm_inc / "cap_wasm.h").write_text(
        f"#define CAP_WASM_MAX_HOSTS {FIXTURE_MAX_HOSTS}\n")
    return d / "caps", d / "plug"


def _plugin(plug, table, requires=("wasm",)):
    """Rewrite the fixture plugin: its shim's table body, and what it asks for."""
    (plug / "plugin.json").write_text(json.dumps(
        {"plugin": 1, "id": "scratch", "version": "0.1.0",
         "requires": [{"cap": c, "range": "^1.0"} for c in requires]}))
    (plug / "shim.c").write_text(SHIM % table)
    return plug


OWN = '    { "plug_refresh", CAP_WASM_HOST_S, (void *) h_refresh },\n'


def _problems(mod, plug, caps):
    """check()'s problems, with an escaped exception counted as one of them.

    Every rule below is a refusal, and a refusal that arrives as a traceback
    out of a CMake custom command is one nobody can act on - so a case whose
    break turns into a crash has to read as a failing case here, not as a
    selftest that stopped.
    """
    return _check_safe(mod, plug, caps)[0]


def _warnings(mod, plug, caps):
    """check()'s warnings - the CAP_WASM_MAX_HOSTS check's own list, which
    passing modules may still carry. [] on an escaped exception: _problems()
    is what turns that into a failing case."""
    return _check_safe(mod, plug, caps)[1]


def _check_safe(mod, plug, caps):
    """(problems, warnings) for one check(), with an escaped exception
    counted as a problem. The one place either _problems() or _warnings()
    actually calls check() - a caller wanting both, like _ceiling_checks(),
    takes this directly instead of running the same check() twice."""
    try:
        problems, warnings, _ = check(mod, [plug], caps)
        return problems, warnings
    except Exception as e:                                  # noqa: BLE001
        return [f"{type(e).__name__}: {e}"], []


def _selftest_checks(d):
    """(name, passed) for every deliberate break, and the control that must
    still pass. Split out of cmd_selftest so that function stays short."""
    caps, plug = _fixtures(d)
    out = []

    def ran(name, mod, table, requires=("wasm",), want=None, second=None,
            badjson=False):
        _plugin(plug, table, requires)
        (plug / "other.c").write_text(second or "/* no table here */\n")
        if badjson:
            (plug / "plugin.json").write_text("{ not json")
        problems = _problems(mod, plug, caps)
        out.append((name, any(want in p for p in problems) if want
                    else not problems))

    clean = _wasm(d / "clean.wasm", imps=["plug_refresh", "cap_wasm_text"])
    ran("a module importing exactly its table passes", clean, OWN)
    ran("cap_wasm_text needs no entry, as cap_wasm.h says",
        _wasm(d / "textonly.wasm", imps=["cap_wasm_text"]), "")

    ran("an import nothing publishes is caught",
        _wasm(d / "stray.wasm", imps=["plug_refresh", "plug_home"]), OWN,
        want="imports `plug_home` and nothing publishes it")
    ran("an import a capability owns names that capability",
        _wasm(d / "cap.wasm", imps=["plug_refresh", "cap_fake_now"]), OWN,
        want="belongs to the `fake` capability")
    granted = _wasm(d / "granted.wasm",
                    imps=["plug_refresh", "cap_fake_now", "cap_fake_text"])
    fake = OWN + "    CAP_FAKE_WASM_HOSTS,\n"
    ran("a table granting a capability the manifest does not require is caught",
        granted, fake, want="manifest does not require it")
    ran("the same module and table pass once the manifest requires it",
        granted, fake, requires=("wasm", "fake"))
    ran("an entry no module imports is caught", clean,
        OWN + '    { "plug_home", CAP_WASM_HOST_V, (void *) h_home },\n',
        want="is granted `plug_home` and does not import it")
    ran("a macro no capability defines refuses the module", clean,
        OWN + "    CAP_TEA_WASM_HOSTS,\n",
        want="no capability defines it")
    ran("a table this cannot read refuses the module", clean,
        OWN + "    host_entries_for(everything),\n",
        want="something in it this cannot read")
    ran("an import from a module other than `env` is caught",
        _wasm(d / "wrongenv.wasm", imps=["plug_refresh"], env="wasi"), OWN,
        want="from `wasi`")

    ran("a memory that can grow is caught",
        _wasm(d / "grows.wasm", imps=["plug_refresh"], mem=(1, 2)), OWN,
        want="memory may grow from 1 to 2 pages")
    ran("a memory with no maximum is caught",
        _wasm(d / "nomax.wasm", imps=["plug_refresh"], mem=(1, None)), OWN,
        want="memory has no maximum")
    ran("a missing aux export is caught",
        _wasm(d / "noheap.wasm", imps=["plug_refresh"], exps=AUX[1:]), OWN,
        want="does not export __heap_base")
    ran("memory.grow in the code is caught",
        _wasm(d / "growop.wasm", imps=["plug_refresh"], code=GROW), OWN,
        want="uses memory.grow")
    ran("an import that is not a function is caught",
        _wasm(d / "impglob.wasm", imps=["plug_refresh"], import_global=True),
        OWN, want="imports the global `env.borrowed`")
    ran("an imported memory is caught",
        _wasm(d / "impmem.wasm", imps=["plug_refresh"], mem=None,
              import_mem=True), OWN,
        want="imports its memory")
    ran("a module with no memory at all is caught",
        _wasm(d / "nomem.wasm", imps=["plug_refresh"], mem=None), OWN,
        want="defines 0 memories")
    ran("a plugin publishing two tables refuses the module", clean, OWN,
        second=SHIM % '    { "plug_home", CAP_WASM_HOST_V, (void *) h },\n',
        want="publishes 2 import tables")
    ran("a manifest this cannot read refuses the module", clean, OWN,
        badjson=True, want="plugin.json:")

    # The capability half of the same discipline. Each needs its own scratch
    # tree, because _fixtures writes the capability once.
    out += _capability_checks(d, clean)
    out += _blocking_checks(d)
    out += _suspend_checks(d)
    out += _ceiling_checks(d)
    return out


def _ceiling_checks(d):
    """PLG-62's own soft ceiling: a table over CAP_WASM_MAX_HOSTS is named
    here, at the count a plugin author can act on, but it is a warning
    now and not a refusal - cap_wasm_host() allocates its table to fit
    rather than sizing a fixed array against this number, so there is
    nothing left for a build-time refusal to protect. The informational
    value stays: which capabilities contributed how much."""
    caps, plug = _fixtures(d / "ceiling", CAP_JSON, CAP_H)
    ceiling = max_hosts(caps)
    out = []

    def table_and_imports(own, add_fake=False):
        """`own` entries of this plugin's own, plus `fake`'s two if asked -
        the caller states the own count directly rather than a total this
        derived a count back out of."""
        table = "".join(f'    {{ "h{i}", CAP_WASM_HOST_V, (void *) h }},\n'
                        for i in range(own))
        imps = [f"h{i}" for i in range(own)]
        if add_fake:
            table += "    CAP_FAKE_WASM_HOSTS,\n"
            imps += ["cap_fake_now", "cap_fake_text"]
        return table, imps

    table, imps = table_and_imports(ceiling)
    _plugin(plug, table, requires=("wasm",))
    mod = _wasm(d / "at-ceiling.wasm", imps=imps + ["cap_wasm_text"])
    problems, warnings = _check_safe(mod, plug, caps)
    out.append(("a table at exactly the ceiling passes with no warning",
               not problems and not warnings))

    # ceiling + 1 total: `fake`'s two plus ceiling - 1 of this plugin's own.
    table, imps = table_and_imports(ceiling - 1, add_fake=True)
    _plugin(plug, table, requires=("wasm", "fake"))
    mod = _wasm(d / "over-ceiling.wasm", imps=imps + ["cap_wasm_text"])
    problems, warnings = _check_safe(mod, plug, caps)
    out.append(("a table one over the ceiling still passes (a warning, not "
               "a refusal)", not problems))
    want = f"over CAP_WASM_MAX_HOSTS ({ceiling}) by 1"
    out.append(("...and is named in a warning, with which capabilities "
               "contributed",
               any(want in w and "from `fake`" in w for w in warnings)))
    return out


# What the build asyncifies for, broken four ways. A gate is worth what it
# refuses and a derivation is worth what it derives, so each of these is a
# module and a table that differ in one thing, and what comes out is checked
# against what should. Nothing here runs wasm-opt: what is under test is the
# argument, and the argument is a property of the declarations and the import
# section. That the rewrite itself works on a real module is
# plugin/test/test_wasm_conformance.py's `suspend` check, on a real WAMR.
# @req PLG-64
CAP_H_BLOCKING = CAP_H.replace(
    '{ "cap_fake_text", CAP_WASM_HOST_BUF, (void *) fake_text }',
    '{ "cap_fake_text", CAP_WASM_HOST_BUF | CAP_WASM_BLOCKS, (void *) fake_text }')

OWN_BLOCKING = ('    { "plug_refresh", CAP_WASM_HOST_S | CAP_WASM_BLOCKS, '
                '(void *) h_refresh },\n')


def _blocking_checks(d):
    out = []

    def derived(name, cap_h, table, imports, want, requires=("wasm",)):
        caps, plug = _fixtures(d / f"blocking-{len(out)}", CAP_JSON, cap_h)
        _plugin(plug, table, requires)
        mod = _wasm(d / f"blocking-{len(out)}.wasm", imps=imports)
        _, imported = imported_names(decode(mod.read_bytes()).imps)
        try:
            got = blocking_imports([plug], imported, caps)
        except Unreadable as e:                                 # noqa: BLE001
            got = [f"{type(e).__name__}: {e}"]
        out.append((name, got == want))

    derived("a verb with no fourth field is not blocking", CAP_H, OWN,
            ["plug_refresh", "cap_wasm_text"], [])
    derived("a plugin's own entry marked CAP_WASM_BLOCKS is", CAP_H,
            OWN_BLOCKING, ["plug_refresh", "cap_wasm_text"], ["plug_refresh"])
    derived("a capability's entry marked CAP_WASM_BLOCKS is, through its macro",
            CAP_H_BLOCKING, OWN + "    CAP_FAKE_WASM_HOSTS,\n",
            ["plug_refresh", "cap_fake_now", "cap_fake_text", "cap_wasm_text"],
            ["cap_fake_text"], requires=("wasm", "fake"))
    # The half that stops this being a list: a verb can wait, and be published
    # to this module, and the module still not import it - in which case
    # instrumenting for it costs bytes for a call site that does not exist.
    #
    # The table has to GRANT the blocking verb for this to test anything. An
    # earlier version of this case used a table that granted nothing, so the
    # blocking set was empty before the intersection was ever reached and the
    # case passed whether or not `imported` was consulted at all. Confirmed by
    # mutation: with the table below, replacing `imported & blocking` with
    # `blocking` in blocking_imports() turns this case red, and with the old
    # one it did not.
    derived("a blocking verb the module does not import is not derived for",
            CAP_H_BLOCKING, OWN + "    CAP_FAKE_WASM_HOSTS,\n",
            ["plug_refresh", "cap_fake_now", "cap_wasm_text"], [],
            requires=("wasm", "fake"))
    return out


BAD_CAPS = [
    ("a wasm_header naming a file that is not there refuses the module",
     CAP_JSON, None, "does not exist"),
    ("a wasm_header defining no CAP_..._WASM_HOSTS refuses the module",
     CAP_JSON, "#pragma once\n/* nothing here grants anything */\n",
     "defines no CAP_..._WASM_HOSTS macro"),
    ("a capability.json with no name refuses the module",
     '{"capability": 1, "wasm_header": "cap_fake_wasm.h"}', CAP_H,
     "has no `name`"),
]


def _capability_checks(d, mod):
    """The refusals that are about the capability rather than the plugin."""
    out = []
    for i, (name, cap_json, cap_h, want) in enumerate(BAD_CAPS):
        caps, plug = _fixtures(d / f"badcap{i}", cap_json, cap_h)
        _plugin(plug, OWN)
        problems = _problems(mod, plug, caps)
        out.append((name, any(want in p for p in problems)))

    # Two capabilities defining one macro: a shim's one line would then grant
    # both and name neither, so it is refused rather than resolved to either.
    caps, plug = _fixtures(d / "twocaps")
    twin = caps / "cap_twin" / "include"
    twin.mkdir(parents=True)
    (twin.parent / "capability.json").write_text(
        CAP_JSON.replace('"fake"', '"twin"').replace("cap_fake", "cap_twin"))
    (twin / "cap_twin_wasm.h").write_text(CAP_H)
    _plugin(plug, OWN)
    out.append(("one macro defined by two capabilities refuses the module",
                any("is defined by" in p
                    for p in _problems(mod, plug, caps))))
    # A LIBRARY PLUGIN publishing a bridge, which is how `https.json` reaches
    # a module: it is composed from two capabilities and so cannot live under
    # caps/, but a module needs it for the one call cap_https's own bridge
    # cannot serve. Scanning only caps/ - which this did until 2026-09-13 -
    # left such a macro undiscovered, and an undiscovered macro means an
    # undiscovered CAP_WASM_BLOCKS: the verb would not be asyncified and the
    # failure would surface as PLG-65 refusing the module for the wrong
    # reason. Checked by granting a fixture plugin's macro and confirming the
    # module may then import its verbs. @req PLG-62
    caps, plug = _fixtures(d / "plugincap")
    lib = caps.parent / "plugins" / "libfake" / "include"
    lib.mkdir(parents=True)
    (lib.parent / "plugin.json").write_text(
        '{"plugin": 1, "id": "libfake", "provides": [{"cap": "lib.fake",'
        ' "version": "1.0.0", "header": "libfake.h",'
        ' "wasm_header": "libfake_wasm.h"}]}\n')
    (lib / "libfake_wasm.h").write_text(
        "#pragma once\n"
        "#define CAP_LIB_FAKE_WASM_HOSTS \\\n"
        '    { "libfake_go", CAP_WASM_HOST_SI | CAP_WASM_BLOCKS, (void *) g }\n')
    _plugin(plug, OWN + "    CAP_LIB_FAKE_WASM_HOSTS,\n",
            requires=("wasm", "lib.fake"))
    # Crash-safe on purpose: with the plugin scan removed this raises rather
    # than answering, and this file's rule is that a break which turns into a
    # traceback must read as a failing case and not as a selftest that
    # stopped (see _problems()).
    try:
        waits = blocking_imports([plug], {"libfake_go"}, caps)
    except Exception:                                         # noqa: BLE001
        waits = None
    out.append(("...and its blocking verb is derived from there",
                waits == ["libfake_go"]))

    return out




def cmd_selftest(a):
    with tempfile.TemporaryDirectory(prefix="wasmcheck-selftest-") as td:
        checks = _selftest_checks(Path(td))
    bad = 0
    for name, ok in checks:
        print(f"  {'ok  ' if ok else 'FAIL'}  {name}")
        bad += not ok
    print(f"wasmcheck selftest: {len(checks)} check(s), {bad} failing")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("check", help="one built module, against its plugin")
    c.add_argument("module")
    # Required, not optional. A module whose build line forgot to say which
    # plugin it belongs to would otherwise get the memory rules and silently
    # skip the reach ones, which is the shape of gate PLAB-20 is about.
    c.add_argument("--plugin", required=True, action="append", metavar="DIR",
                   help="a plugin directory this module is built from; "
                        "repeat it for a bundle, whose one `env` is the union")
    c.set_defaults(fn=cmd_check)
    y = sub.add_parser("asyncify", help="rewrite a module so its blocking "
                                        "imports suspend it instead")
    y.add_argument("module")
    y.add_argument("--plugin", required=True, action="append", metavar="DIR",
                   help="a plugin directory this module is built from; "
                        "repeat it for a bundle, whose one `env` is the union")
    y.set_defaults(fn=cmd_asyncify)
    o = sub.add_parser("overhead", help="how much of a module asyncify "
                                        "instrumented, against the baseline")
    o.add_argument("--module", required=True, action="append")
    o.add_argument("--plugin-id", required=True, action="append",
                   help="the plugin each --module belongs to, in the same order")
    o.add_argument("--record", action="store_true",
                   help="rewrite the baseline from what was measured")
    o.set_defaults(fn=cmd_overhead)
    s = sub.add_parser("selftest", help="break it, and confirm each break is caught")
    s.set_defaults(fn=cmd_selftest)
    a = ap.parse_args()
    sys.exit(a.fn(a))


if __name__ == "__main__":
    main()
