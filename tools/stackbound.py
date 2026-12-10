#!/usr/bin/env python3
"""stackbound - a task's worst-case stack, bounded from the compiler's call graph.

    python3 tools/stackbound.py check <build-dir> [--elf F]   every task in stackbound.json
    python3 tools/stackbound.py show <build-dir> <task>        the deepest path, frame by frame
    python3 tools/stackbound.py todo <build-dir>                what stackbound.json must answer
    python3 tools/stackbound.py selftest                       prove it fails when it should

The build is made with PANEL_STACK_GRAPH=1 (panel/CMakeLists.txt), so every
object writes GCC's `-fcallgraph-info=su`: each function's frame in bytes and
whom it calls. A function GCC did not compile in this build (newlib, libgcc, a
prebuilt blob) is read from the linked ELF instead, and one the chip runs from
ROM from IDF's ROM ELF ($ESP_ROM_ELF_DIR): on Xtensa's windowed ABI every
function opens with `entry a1, N` and N is its whole frame, and its direct
calls are its call4/call8/call12 targets.

Anything neither source can answer must be stated in tools/stackbound.json,
with why: where an indirect call can go (`indirect`), and a byte bound for a
function with no body here (`bound`, e.g. ROM). Unknown is a FAIL, never 0,
and so is a frame GCC calls dynamic, and recursion through no function
`recursion` declares with a depth (`reentry` is a depth of one). A task
passes when chain + subtree + the interrupt context frame fits its stack with
`margin` to spare. A `levels` entry is a recursion whose depth the code caps:
what one level costs, by direct calls, must stay within its stated bytes, a `reentry` function left out of it (it is
open once on a path, not once a level). @req UI-90 @req DEV-21
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CONFIG = ROOT / "tools" / "stackbound.json"
ENGINE = ROOT / "lumilang" / "engine"

NODE = re.compile(r'node: \{ title: "([^"]+)" label: "([^"]*)"')
EDGE = re.compile(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"')
FRAME = re.compile(r'\\n(\d+) bytes \((\w+(?:,\w+)*)\)')
INDIRECT = "__indirect_call"


class Unbounded(Exception):
    pass


def base(title):
    """A GCC clone (`f$constprop$0`, `f$isra$0`, `f$part$0`) under its own name."""
    return title.split("$", 1)[0]


def compiled(build):
    """(source, object) for every C/C++ compile of the build that asked for a call graph."""
    db = Path(build) / "compile_commands.json"
    for e in json.loads(db.read_text()) if db.exists() else []:
        cmd = e.get("command", "")
        m = re.search(r" -o (\S+)", cmd)
        if "-fcallgraph-info" in cmd and m and not e["file"].endswith((".S", ".s")):
            yield e["file"], Path(e["directory"]) / m.group(1)


def ci_files(build):
    """This build's own .ci files: a build directory reused across branches keeps the .ci of an object no
    longer built, and one stale graph can reach code this image does not have."""
    if not (Path(build) / "compile_commands.json").exists():
        return sorted(Path(build).rglob("*.ci"))
    return [ci for _, obj in compiled(build) if (ci := obj.with_suffix(".ci")).exists()]


def load_ci(build):
    """{title: (bytes, qualifier)} and {title: set(callees)} over the build's .ci files."""
    frames, calls = {}, {}
    for ci in ci_files(build):
        for line in ci.read_text(errors="replace").splitlines():
            m = NODE.search(line)
            if m:
                f = FRAME.search(m.group(2))
                if f:   # a weak and a strong definition share a title: keep the larger
                    n, q = int(f.group(1)), f.group(2)
                    old = frames.get(m.group(1))
                    if old is None or n > old[0] or "dynamic" in q:
                        frames[m.group(1)] = (n, q)
                continue
            m = EDGE.search(line)
            if m:
                calls.setdefault(m.group(1), set()).add(m.group(2))
    return frames, calls


ELF_WHY = {}   # (function, callee): the disassembled line that made the edge, for a FAIL's path


def elf_line(fn, lit, line):
    """One disassembled instruction into fn's [frame, direct callees, has a callx, name]."""
    m = re.search(r"\sentry\s+a1, (\d+)", line)
    if m and fn[0] is None:
        fn[0] = int(m.group(1))
    m = re.search(r"\sl32r\s+(a\d+), .*\([0-9a-f]+ <([^>+]+)>\)", line)
    if m:
        lit[m.group(1)] = m.group(2)
        return
    m = re.search(r"\scall(?:4|8|12)\s+[0-9a-f]+ <([^>+]+)>", line)
    if m:
        fn[1].add(m.group(1))
        ELF_WHY.setdefault((fn[3], m.group(1)), line.strip())
    m = re.search(r"\s(callx(?:4|8|12)|jx)\s+(a\d+)", line)
    if m and m.group(2) in lit:
        fn[1].add(lit[m.group(2)])
        ELF_WHY.setdefault((fn[3], lit[m.group(2)]), line.strip() + " via a literal")
        if m.group(1) == "jx" and fn[0] is None:
            fn[0] = 0   # a ROM jump-table stub (`__call_x`): no frame, a tail jump
    elif m and m.group(1) != "jx":
        fn[2] = True
    m = re.match(r"^\s*[0-9a-f]+:\s+\S+\s+(a\d+)", line)
    if m and m.group(1) in lit:
        del lit[m.group(1)]   # the register was written by something else


INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):\s+(\S+)")
LOCAL_TARGET = re.compile(r"\s([0-9a-f]+) <([^>+]+)\+0x[0-9a-f]+>\s*$")
CALL_OPERAND = re.compile(r"(call(?:4|8|12))\s+0x([0-9a-f]+)")
LITERAL_OPERAND = re.compile(r"l32r\s+(a\d+),\s+0x([0-9a-f]+)")
SECTION_ROW = re.compile(r"^\s*\d+\s+\S+\s+([0-9a-f]+)\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)\s+2\*\*")
FUNCTION_HEAD = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
JUMPS = ("j", "jx", "ret", "ret.n", "retw", "retw.n")
RESYNC_WINDOW = 0x40   # bytes decoded again from a branch target that lies inside an instruction
SLOT = 0x100   # bytes of the blob read_windows() gives each window
NO_OPERATION_SHORT, NO_OPERATION_LONG = bytes.fromhex("3df0"), bytes.fromhex("f02000")   # `nop.n` and `nop`: a run of the first brings a sweep back in step


def instruction_rows(block):
    """[(address, mnemonic, line)] of a function's disassembly lines."""
    found = ((INSTRUCTION.match(line), line) for line in block)
    return [(int(hit.group(1), 16), hit.group(2), line) for hit, line in found if hit]


def branch_targets(rows, name):
    """The addresses inside function `name` that its branches name (a call goes elsewhere)."""
    found = ((LOCAL_TARGET.search(line), mnemonic) for _, mnemonic, line in rows)
    return {int(hit.group(1), 16) for hit, mnemonic in found if hit and hit.group(2) == name and not mnemonic.startswith("call")}


def inside_target(targets, at, following):
    """The first branch target that lies strictly inside the instruction at `at` (which ends where `following` begins)."""
    return min((candidate for candidate in targets if following and at < candidate < following), default=None)


def meeting(fresh, starts, following):
    """Where the lines read again first fall on a boundary of the first sweep, at or past `following`: an index, or None."""
    return next((index for index, (at, _, _) in enumerate(fresh) if at in starts and at >= following), None)


def resynced(block, name, decode):
    """One function's disassembly lines with the stretches objdump decoded out of step set right.

    objdump sweeps a function linearly. A padding byte after a `j` leaves the sweep one byte off, and it reads the real
    instructions that follow as others until it happens to meet a boundary again: `movi a9, 101; movi.n a14, 0` became
    `addx4 a9, a2, a0; call8 <a function of libstdc++>` in picolibc's __d_vfprintf, an edge that moved with the image's layout and
    that no stack could follow. A branch into the middle of a decoded instruction shows where the sweep is off:
    `decode(start)` reads the bytes again from that target, and the lines read again replace the ones up to the first
    boundary both sweeps share. Only the instruction straight after a jump or a return is read again, where a pad byte puts the
    sweep off: a branch decoded out of step is no evidence of the next one, and real code is never replaced. When the two sweeps
    share no boundary within RESYNC_WINDOW both are kept: an edge too many, never one too few."""
    rows = instruction_rows(block)
    starts, targets = {at for at, _, _ in rows}, branch_targets(rows, name)
    out, position, after_jump = [], 0, False
    while position < len(rows):
        at, mnemonic, line = rows[position]
        following = rows[position + 1][0] if position + 1 < len(rows) else None
        target = inside_target(targets, at, following) if after_jump else None
        after_jump = mnemonic in JUMPS
        fresh = decode(target) if target is not None else []
        meet = meeting(fresh, starts, following)
        if meet is None:   # nothing to put right, or no boundary in common: this line stays, and what was read again with it
            out.append(line)
            out.extend(again for _, _, again in fresh)
            position += 1
            continue
        out.extend(again for _, _, again in fresh[:meet])
        while position < len(rows) and rows[position][0] < fresh[meet][0]:
            position += 1
    return out


def signed(word):
    """A 32-bit address objdump prints, as the distance below zero it is when it reaches back past the blob's start."""
    return word - (1 << 32) if word >= 1 << 31 else word


def elf_sections(elf, listing_command):
    """[(address, size, offset in the file)] of the image's sections."""
    text = subprocess.run([listing_command, "-h", str(elf)], capture_output=True, text=True, check=True).stdout
    found = (SECTION_ROW.match(line) for line in text.splitlines())
    return [(int(hit.group(2), 16), int(hit.group(1), 16), int(hit.group(3), 16)) for hit in found if hit]


def window_blob(image, sections, starts):
    """(bytes, [(offset, start)]): each window in a slot after a run of nops that puts a sweep in step, at an offset that
    agrees with its address modulo 4, which is all a call's or an l32r's target depends on besides its distance."""
    blob, slots = bytearray(), []
    for index, start in enumerate(starts):
        where = next((off + start - virtual_address for virtual_address, size, off in sections if virtual_address <= start < virtual_address + size), None)
        shift = start & 3
        lead = NO_OPERATION_SHORT * (8 + (shift in (1, 2))) + (NO_OPERATION_LONG if shift & 1 else b"")   # an odd offset needs a 3-byte nop
        body = image[where:where + RESYNC_WINDOW] if where is not None else b""
        slots.append((index * SLOT + len(lead), start))
        blob.extend(lead + body + bytes(SLOT - len(lead) - len(body)))
    return bytes(blob), slots


def window_line(rest, at, counter, names, word):
    """One line of the blob's disassembly as a sweep of the image would print it: a call and an l32r with their symbols."""
    call, load = CALL_OPERAND.match(rest), LITERAL_OPERAND.match(rest)
    if call:
        target = signed(int(call.group(2), 16)) - at + counter
        rest = f"{call.group(1)}\t{target:x}" + (f" <{names[target]}>" if target in names else "")
    elif load:   # the literal it reads, and the symbol that literal names
        literal = signed(int(load.group(2), 16)) - at + counter
        value = word(literal)
        rest = f"l32r\t{load.group(1)}, {literal:x}" + (f" ({value:x} <{names[value]}>)" if value in names else "")
    return (counter, rest.split()[0], f"  {counter:x}:\t{rest}")


def read_windows(elf, listing_command, starts, names):
    """{start: [(address, mnemonic, line)]}: RESYNC_WINDOW bytes of the image from each start, decoded from there, as
    objdump prints a linear sweep (a call and an l32r with the symbol they name, taken from `names`). One objdump run reads
    them all."""
    if not starts:
        return {}
    sections, image = elf_sections(elf, listing_command), Path(elf).read_bytes()

    def word(address):
        return next((int.from_bytes(image[off + address - virtual_address:off + address - virtual_address + 4], "little")
                     for virtual_address, size, off in sections if virtual_address <= address < virtual_address + size), None)

    blob, slots = window_blob(image, sections, starts)
    with tempfile.TemporaryDirectory() as scratch:
        (Path(scratch) / "windows.bin").write_bytes(blob)
        text = subprocess.run([listing_command, "-D", "-b", "binary", "-m", "xtensa", "--no-show-raw-insn", str(Path(scratch) / "windows.bin")],
                              capture_output=True, text=True, check=True).stdout
    out = {start: [] for start in starts}
    for line in text.splitlines():
        hit = re.match(r"^\s*([0-9a-f]+):\s+(\S.*)$", line)
        base, start = slots[int(hit.group(1), 16) // SLOT] if hit else (0, 0)
        if hit and base <= int(hit.group(1), 16) < base + RESYNC_WINDOW:
            at = int(hit.group(1), 16)
            out[start].append(window_line(hit.group(2), at, start + at - base, names, word))
    return out


def function_blocks(text, size):
    """({name: [frame, callees, has a callx, name]}, [(name, its disassembly lines)]) of an objdump -d listing."""
    functions, blocks, current, end = {}, [], None, None
    for line in text.splitlines():
        head = FUNCTION_HEAD.match(line)
        a = re.match(r"^\s*([0-9a-f]+):", line)
        if head:
            at = int(head.group(1), 16)
            current, end = head.group(2), (at + size[(at, head.group(2))] if size.get((at, head.group(2))) else None)
            functions[current] = [None, set(), False, current]
            blocks.append((current, []))
        elif a and end is not None and int(a.group(1), 16) >= end:
            current = None   # past the symbol's size: a blob's unnamed function, not this one's body
        if current is not None and not head:
            blocks[-1][1].append(line)
    return functions, blocks


def symbol_labels(elf, listing_command, text):
    """{address: name}: the symbols of the image, the label objdump gives a function's first address over the others."""
    labels = {}
    for line in subprocess.run([listing_command.replace("objdump", "nm"), str(elf)], capture_output=True, text=True, check=True).stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "TtWwAa":
            labels.setdefault(int(parts[0], 16), parts[2])
    labels.update({int(hit.group(1), 16): hit.group(2) for hit in map(FUNCTION_HEAD.match, text.splitlines()) if hit})
    return labels


def windows_read_again(blocks, elf, listing_command, labels):
    """{start: lines}: every stretch some function's sweep needs read again; one reading can show another to read."""
    again = {}
    while True:
        wanted = set()

        def recall(start, wanted=wanted):
            return again[start] if start in again else (wanted.add(start) or [])

        for name, lines in blocks:
            resynced(lines, name, recall)
        if not wanted:
            return again
        again.update(read_windows(elf, listing_command, sorted(wanted), labels))


def load_elf(elf, listing_command):
    """{name: (entry bytes, set(direct callees), has an unresolved callx)} from the disassembly.

    A `callx` through a register last loaded by `l32r` from a literal that names
    a symbol is a direct call by another spelling (a far call, often into ROM);
    any other `callx` is indirect and stackbound.json must say where it goes."""
    if not elf:
        return {}
    out = subprocess.run([listing_command, "-d", "--no-show-raw-insn", str(elf)],
                         capture_output=True, text=True, check=True).stdout
    functions, blocks = function_blocks(out, symbol_sizes(elf, listing_command.replace("objdump", "nm")))
    again = windows_read_again(blocks, elf, listing_command, symbol_labels(elf, listing_command, out))
    for name, lines in blocks:
        lit = {}
        for line in resynced(lines, name, again.__getitem__):
            elf_line(functions[name], lit, line)
    return {name: (record[0], record[1], record[2]) for name, record in functions.items() if record[0] is not None}


class Graph:
    def __init__(self, frames, calls, elf, cfg, aliases=None):
        self.frames, self.calls, self.elf, self.cfg = frames, calls, elf, cfg
        self.aliases = aliases or {}
        self.memo = {}

    def resolve(self, name):
        """A config name ("file.c:fn" or "fn") to its .ci title, or the name itself."""
        known = set(self.frames) | set(self.calls)
        if name in known:
            return name
        hits = [t for t in known if base(t).endswith("/" + name)]
        if len(hits) > 1:
            raise Unbounded(f"{name}: names {len(hits)} functions - qualify it")
        return hits[0] if hits else name

    def short(self, t):
        return base(t).rsplit("/", 1)[-1]

    def callees(self, fn):
        out = set()
        for c in self.calls.get(fn, ()):
            if c == INDIRECT:
                out |= self.indirect(fn)
            else:
                out.add(c)
        # A weak definition is titled by its file ("cap_control.c:ctrl_input")
        # and the linker may bind the call to a strong one of the same name:
        # count both. Not a clone (`f$part$0`): that is f's own body, not another f.
        out |= {c.split(":")[-1] for c in out
                if ":" in c and "$" not in c and c.split(":")[-1] in self.frames}
        cut = self.cfg.get("cut", {}).get(self.short(fn), {}).get("calls", [])
        return {c for c in out if self.short(c) not in cut}

    def indirect(self, fn):
        targets = self.cfg.get("indirect", {}).get(self.short(fn))
        if isinstance(targets, dict):
            targets = targets["to"]
        if targets is None:
            raise Unbounded(f"{self.short(fn)} makes an indirect call stackbound.json does not resolve")
        return self.named(fn, targets)

    def named(self, fn, targets):
        """stackbound.json's targets for an indirect call in fn; "?name" is a
        target this image may not link (a module composed out)."""
        return {self.resolve(t.lstrip("?")) for t in targets
                if not t.startswith("?") or self.known(t[1:])}

    def known(self, name):
        fn = self.resolve(name)
        return fn in self.frames or fn.split(":")[-1] in self.elf

    def frame(self, fn):
        """(bytes, direct callees) of one function, from whichever source knows it."""
        bound = self.cfg.get("bound", {}).get(self.short(fn))
        if bound is not None:
            return bound["bytes"], set()
        if self.short(fn) in self.cfg.get("terminal", {}):
            return self.frame_only(fn), set()
        if fn in self.frames:
            n, q = self.frames[fn]
            if "dynamic" in q and "bounded" not in q:
                extra = self.cfg.get("dynamic", {}).get(self.short(fn))
                if extra is None:
                    raise Unbounded(f"{self.short(fn)}: GCC calls its frame dynamic")
                n += extra["bytes"]
            return n, self.callees(fn)
        if fn in self.calls:   # a node with calls and no frame is an alias
            return 0, self.callees(fn)
        name = fn.split(":")[-1]
        cut = self.cfg.get("cut", {}).get(name, {}).get("calls", [])
        if name.startswith("__real_") and name not in self.elf:
            name = name[7:]   # the linker's --wrap: __real_x is x
        name = name if name in self.elf else self.aliases.get(name, name)
        if name in self.elf:
            n, direct, callx = self.elf[name]
            if callx:
                direct = direct | self.indirect(name)
            return n, {c for c in direct if self.short(c) not in cut}
        raise Unbounded(f"{self.short(fn)}: no frame in the call graph or the ELF, and no bound")

    def frame_only(self, fn):
        """A function that never returns into its caller's work (it resets the
        chip): its own frame counts, what it reaches on the way down does not."""
        if fn in self.frames:
            return self.frames[fn][0]
        name = fn.split(":")[-1]
        if name in self.elf:
            return self.elf[name][0]
        raise Unbounded(f"{self.short(fn)}: terminal, but no frame")

    def succ(self, node):
        """(own frame, callee nodes) of a node: a function and the `via`
        narrowings in force above it (snprintf's vfprintf writes to a string,
        never to stdout)."""
        if node in self.memo:
            return self.memo[node]
        fn, via = node
        me = self.short(fn)
        for callee, targets in self.cfg.get("via", {}).get(me, {}).items():
            via = frozenset(v for v in via if v[0] != callee) | {(callee, tuple(targets))}
        narrowed = dict(via).get(me)
        own, callees = self.frame(fn)
        if narrowed is not None:
            callees = {c for c in callees if c not in self.indirect(fn)}
            callees |= self.named(fn, narrowed)
        self.memo[node] = (own, [(c, via) for c in sorted(callees)])
        return self.memo[node]

    def depth(self, fn):
        """How often a declared recursive function may be open on one path:
        `recursion` states it, a `reentry` function is open at most once."""
        me = self.short(fn)
        if me in self.cfg.get("reentry", {}):
            return 1
        r = self.cfg.get("recursion", {}).get(me)
        return r["depth"] if r else None

    def sccs(self, root):
        """The strongly connected components below root, callees first (Tarjan)."""
        index, low, on, stack, out = {}, {}, set(), [], []
        work = [(root, 0)]
        while work:
            v, i = work.pop()
            if i == 0:
                index[v] = low[v] = len(index)
                stack.append(v)
                on.add(v)
            kids = self.succ(v)[1]
            if i < len(kids):
                work.append((v, i + 1))
                w = kids[i]
                if w not in index:
                    work.append((w, 0))
                elif w in on:
                    low[v] = min(low[v], index[w])
                continue
            for w in kids:
                if w in on:
                    low[v] = min(low[v], low[w])
            if low[v] == index[v]:
                comp = []
                while True:
                    w = stack.pop()
                    on.discard(w)
                    comp.append(w)
                    if w == v:
                        break
                out.append(comp)
        return out

    def heads(self, comp):
        """The declared recursive functions of a cycle."""
        return {v for v in comp if self.depth(v[0]) is not None}

    def order(self, rest):
        """rest callees first; a loop through no declared function is a FAIL
        naming it."""
        done, out = set(), []
        for start in sorted(rest):
            if start in done:
                continue
            trail, work = [start], [iter(self.succ(start)[1])]
            while work:
                w = next((w for w in work[-1] if w in rest and w not in done), None)
                if w is None:
                    done.add(trail[-1])
                    out.append(trail.pop())
                    work.pop()
                elif w in trail:
                    loop = trail[trail.index(w):] + [w]
                    raise Unbounded("recursion: " + " -> ".join(self.short(x[0]) for x in loop))
                else:
                    trail.append(w)
                    work.append(iter(self.succ(w)[1]))
        return out

    def worst(self, fn):
        """(bytes, deepest path) of fn's subtree.

        Every loop must pass through a function `recursion` or `reentry`
        declares, and each is open at most its `depth` times on a path. In a
        component with several, the bound is the smaller of two safe ones:
        the sum of their depths shared among them (per_k), and each one's
        own depth times its own cost (per_head). For one it is exact."""
        root = (fn, frozenset())
        best, layers = {}, []   # node -> (bytes, (next, component, heads left))
        for ci, comp in enumerate(self.sccs(root)):
            v0 = comp[0]
            if len(comp) == 1 and v0 not in self.succ(v0)[1]:
                own, kids = self.succ(v0)
                best[v0] = self.pick(own, kids, (), best, None, None)
                continue
            inside = set(comp)
            heads = self.heads(comp)
            rest = self.order(inside - heads)
            budget = sum(self.depth(h[0]) for h in heads)
            per_k = []
            for k in range(budget + 1):
                layer = {}
                for h in sorted(heads) if k else ():
                    own, kids = self.succ(h)
                    layer[h] = self.pick(own, kids, inside, best, (ci, k - 1), per_k[k - 1])
                for v in rest:
                    own, kids = self.succ(v)
                    layer[v] = self.pick(own, kids, inside, best, (ci, k), layer)
                per_k.append(layer)
            layers.append((ci, per_k))
            each = self.per_head(heads, rest, inside, best) if len(heads) > 1 else {}
            for v in comp:
                best[v] = (min(per_k[budget][v][0], each.get(v, per_k[budget][v][0])), (v, ci, budget))
        return best[root][0], self.path(root, best, dict(layers))

    def per_head(self, heads, rest, inside, best):
        """The other bound for a component with several declared functions:
        a path is a head-free start, then each declared function's visits,
        each followed by a head-free run, so it is at most the start plus
        every head's depth times its own frame and longest run (whichever of
        this and the shared budget is smaller holds; both are safe)."""
        seg = {}
        def run(kids):   # the longest head-free run below, ending at a head or leaving
            return max([0] + [seg[c] if c in seg else best[c][0] for c in kids
                              if c not in heads and (c in seg or c not in inside)])
        for v in rest:
            own, kids = self.succ(v)
            seg[v] = own + run(kids)
        visits = sum(self.depth(h[0]) * (self.succ(h)[0] + run(self.succ(h)[1])) for h in heads)
        return {v: (seg.get(v, 0)) + visits for v in inside}

    @staticmethod
    def pick(own, kids, inside, best, at, layer):
        """own + the deepest callee: in the component, from `layer` (at its
        place `at`); outside it, its finished bound."""
        top, nxt = 0, None
        for c in kids:
            got = layer.get(c) if c in inside else best.get(c)
            if got is not None and got[0] > top:
                top, nxt = got[0], ((c,) + at if c in inside else (c, None, None))
        return own + top, nxt

    @staticmethod
    def path(node, best, layers):
        out, ci, k = [], None, None
        while node is not None:
            if ci is None:
                step = best[node][1]
                if step and step[0] == node and step[1] is not None:
                    _, ci, k = step     # into the component's layers
                    continue
            else:
                step = layers[ci][k].get(node, (0, None))[1]
            out.append(node[0])
            if step is None:
                break
            node, ci, k = step
        return tuple(out)

    def direct(self, fn):
        """fn's direct calls, from whichever source frame() reads it from."""
        if fn in self.calls:
            return {c for c in self.calls[fn] if c != INDIRECT}
        name = fn.split(":")[-1]
        return set(self.elf.get(self.aliases.get(name, name) if name not in self.elf else name,
                                (0, set(), False))[1])

    def steps(self, fn):
        """Who fn can call, for a chain step: its direct calls, and its
        indirect ones only where stackbound.json resolves them. A chain counts
        frames, not subtrees, so an unresolved indirect elsewhere in fn is not
        this bound's business."""
        out = {c for c in self.calls.get(fn, ()) if c != INDIRECT}
        out |= set(self.elf.get(fn.split(":")[-1], (0, set(), False))[1])
        if self.short(fn) in self.cfg.get("indirect", {}):
            out |= self.indirect(fn)
        return out

    def chain(self, names):
        """Frames on the way from the task's entry to the root; each step must be a real call."""
        total, prev = 0, None
        for name in names:
            fn = self.resolve(name)
            if prev is not None and fn not in self.steps(prev):
                raise Unbounded(f"{self.short(prev)} does not call {self.short(fn)}")
            total += self.frame_only(fn)
            prev = fn
        return total, prev


def bound_task(g, task):
    chain = task.get("chain", [])
    above, last = g.chain(chain) if chain else (0, None)
    root = g.resolve(task["root"])
    if last is not None and root not in g.steps(last):
        raise Unbounded(f"{g.short(last)} does not call {g.short(root)}")
    sub, path = g.worst(root)
    return above, sub, path


def rom_aliases(cfg):
    """IDF's names for ROM functions (`PROVIDE ( a = b );`) to the ROM ELF's."""
    idf = os.environ.get("IDF_PATH")
    out = {}
    if idf and cfg.get("rom_ld"):
        for ld in sorted((Path(idf) / cfg["rom_ld"]).glob("*.ld")):
            for a, b in re.findall(r"PROVIDE\s*\(\s*(\w+)\s*=\s*([A-Za-z_]\w*)\s*\)", ld.read_text()):
                out[a] = b
    return out


def symbol_sizes(elf, nm):
    """{(address, name): size} of the functions `nm -S` sizes."""
    r = subprocess.run([nm, "-S", "--defined-only", str(elf)], capture_output=True, text=True)
    out = {}
    for line in r.stdout.splitlines() if r.returncode == 0 else ():
        parts = line.split()
        if len(parts) == 4 and parts[2] in "TtWw":
            out[(int(parts[0], 16), parts[3])] = int(parts[1], 16)
    return out


def same_address(elfs, nm):
    """Every symbol name to the name objdump gives the function at its address
    (`sin` is disassembled as `_sin`; an image's absolute `__nedf2` is the
    ROM's `__call___nedf2`)."""
    by_addr, names = {}, []
    for elf in elfs:
        if not elf:
            continue
        out = subprocess.run([nm, str(elf)], capture_output=True, text=True, check=True).stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) == 3 and parts[1] in "TtWAa":
                addr = int(parts[0], 16)
                names.append((parts[2], addr))
                by_addr.setdefault(addr, []).append(parts[2])
    return {n: others for n, a in names for others in [by_addr[a]] if len(others) > 1}


def rom_elf(cfg):
    d = os.environ.get("ESP_ROM_ELF_DIR")
    return Path(d) / cfg["rom_elf"] if d and cfg.get("rom_elf") else None


def missing_ci(build):
    """C and C++ sources compiled for a call graph whose .ci is not there: an
    object restored from a compiler cache before ccache 4.10 writes none."""
    return [src for src, obj in compiled(build) if not obj.with_suffix(".ci").exists()]


def compile_seconds(build):
    """{object path: seconds its last compile took}, from ninja's log (format 5 and later)."""
    log = Path(build) / ".ninja_log"
    took = {}
    for line in log.read_text(errors="replace").splitlines()[1:] if log.exists() else []:
        fields = line.split("\t")
        if len(fields) >= 4 and fields[0].isdigit() and fields[1].isdigit():
            took[os.path.abspath(Path(build) / fields[3])] = (int(fields[1]) - int(fields[0])) / 1000
    return took


def stale_ci(build, slack=2.0):
    """Sources whose .ci predates the compile that wrote their object: a cache hit that
    restores no .ci leaves the last build's graph beside a new object. GCC writes the .ci
    before the assembler writes the object, so the compile's own time is allowed."""
    took = compile_seconds(build)
    stale = []
    for source, object_file in compiled(build):
        call_graph = object_file.with_suffix(".ci")
        if object_file.exists() and call_graph.exists():
            started = object_file.stat().st_mtime - took.get(os.path.abspath(object_file), 0) - slack
            if call_graph.stat().st_mtime < started:
                stale.append(source)
    return stale


def graph(build, elf, objdump, cfg):
    """The build's call graph with the ELFs behind it, or None having said why."""
    frames, calls = load_ci(build)
    if not frames:
        print(f"stackbound: no .ci files under {build} - build it with PANEL_STACK_GRAPH=1")
        return None
    missing = missing_ci(build)
    if missing:
        print(f"stackbound: {len(missing)} objects have no .ci (first: {missing[0]}) - "
              "built through a compiler cache? A hit before ccache 4.10 writes none")
        return None
    stale = stale_ci(build)
    if stale:
        print(f"stackbound: {len(stale)} objects have a .ci older than their compile (first: {stale[0]}) - "
              "a compiler cache hit that restored the object and not its call graph?")
        return None
    rom = rom_elf(cfg)
    if cfg.get("rom_elf") and not (rom and rom.exists()):
        print(f"stackbound: no ROM ELF ({cfg['rom_elf']}) - run under IDF's export.sh")
        return None
    code = {**load_elf(rom, objdump), **load_elf(elf, objdump)}
    aliases = rom_aliases(cfg)
    for name, others in same_address((rom, elf), objdump.replace("objdump", "nm")).items() if objdump else ():
        hit = next((o for o in others if o in code), None)
        if hit and name not in code and aliases.get(name) not in code:
            aliases[name] = hit
    return Graph(frames, calls, code, cfg, aliases)


def path_to(g, root, short):
    """The shortest call path from `root` to a function named `short`: where an unbounded call was reached."""
    prev, todo = {root: None}, [root]
    for fn in todo:
        if g.short(fn) == short:
            out = []
            while fn is not None:
                out.append(g.short(fn))
                fn = prev[fn]
            return out[::-1]
        try:
            kids = g.frame(fn)[1]
        except Unbounded:
            continue
        for k in sorted(kids):
            if k not in prev:
                prev[k] = fn
                todo.append(k)
    return []


# What a PSRAM-stack task may never reach (DEV-35): IDF asserts in the cache-off entry when the caller's stack is external.
FLASH_REACH = re.compile(r"(spi_flash_disable_interrupts_caches_and_other_cpu|(esp_flash|spi_flash)_(write|erase)\w*|"
                         r"nvs_\w+|esp_partition_(write|erase)\w*|esp_ota_\w+)$")


def flash_path(graph, root):
    """The shortest call path from `root` to a flash write, erase or cache-off entry, or []. @req DEV-35"""
    previous, todo = {root: None}, [root]
    for function in todo:
        if FLASH_REACH.match(graph.short(function).split(":")[-1]):
            out = []
            while function is not None:
                out.append(graph.short(function))
                function = previous[function]
            return out[::-1]
        for callee in sorted(graph.frame(function)[1]):
            if callee not in previous:
                previous[callee] = function
                todo.append(callee)
    return []


def check(build, elf, objdump, cfg, show=None):
    g = graph(build, elf, objdump, cfg)
    if g is None:
        return 2
    ctx, margin, bad = cfg["context_bytes"], cfg["margin"], 0
    for name, task in cfg["tasks"].items():
        if show and name != show:
            continue
        try:
            above, sub, path = bound_task(g, task)
        except Unbounded as e:
            print(f"FAIL  {name}: unbounded - {e}")
            via = path_to(g, g.resolve(task["root"]), str(e).split()[0])
            if via:
                print("      reached by " + " -> ".join(via))
                for a, b in zip(via, via[1:]):
                    if (a, b) in ELF_WHY:
                        print(f"        {a} -> {b}: {ELF_WHY[(a, b)]}")
            bad += 1
            continue
        total = above + sub + ctx
        room = int(task["stack"] * (1 - margin))
        ok = total <= room
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'}  {name}: {total} B worst case (chain {above} + "
              f"{g.short(path[0])} {sub} + context {ctx}) of {task['stack']} B; "
              f"limit {room} B leaves {int(margin * 100)}% spare")
        if show:
            for fn in path:
                print(f"        {g.frame(fn)[0]:6d}  {g.short(fn)}")
        if task.get("psram"):
            via = flash_path(g, g.resolve(task["root"]))
            bad += bool(via)
            print(f"FAIL  {name}: a PSRAM stack reaches flash: " + " -> ".join(via) if via
                  else f"ok    {name}: a PSRAM stack, and nothing it calls reaches flash or turns the cache off")
    bad += check_levels(g, cfg, show)
    return 1 if bad else 0


def check_levels(g, cfg, show):
    """How many `levels` entries are over their budget or unbounded."""
    bad = 0
    for name, lv in cfg.get("levels", {}).items():
        if show and name != show:
            continue
        try:
            n, loop = level(g, g.resolve(name))
        except Unbounded as e:
            print(f"FAIL  {name}: unbounded - {e}")
            bad += 1
            continue
        ok = n <= lv["bytes"]
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'}  {name}: {n} B a level ({' -> '.join(g.short(f) for f in loop)}), "
              f"budget {lv['bytes']} B; {lv['depth']} levels {n * lv['depth']} B")
    return bad


def stale_levels(levels, engine=ENGINE):
    """The `lumilang.c:fn` levels whose function no engine source defines: the graph has no frame for them and `check` raises."""
    source = "\n".join(path.read_text() for path in sorted(engine.iterdir()) if path.suffix in (".c", ".h", ".inc"))
    return [name for name in levels if name.startswith("lumilang.c:")
            and not re.search(rf"^static\b[^\n(]*\b{re.escape(name.split(':')[1])}\(", source, re.M)]


def level(g, fn):
    """(bytes, loop) of the costliest way fn calls itself again: its own frame
    and every frame on the way back, by direct calls only. Another loop on the
    way back is a FAIL: then a level has no single cost."""
    if fn not in g.frames:
        raise Unbounded(f"{g.short(fn)} has no frame in this build's graph: delete the level or name the function that took its place")
    back, todo = {fn}, [fn]
    once = set(g.cfg.get("reentry", {}))   # open once on a path: a detour, not a part of what repeats per level
    callers = {}
    for f, cs in g.calls.items():
        for c in cs:
            callers.setdefault(c, set()).add(f)
    while todo:   # everything that reaches fn again
        for c in callers.get(todo.pop(), ()):
            if c not in back and (g.short(c) not in once or c == fn):
                back.add(c)
                todo.append(c)
    memo = {}

    def run(v, path):   # frames from v until the call back into fn
        if v == fn:
            return 0, ()
        if v in path:
            raise Unbounded("recursion inside a level: " + " -> ".join(g.short(p) for p in path + (v,)))
        if v not in memo:
            best = max([run(c, path + (v,)) for c in g.direct(v) & back], default=(0, ()))
            memo[v] = (g.frames[v][0] + best[0], (v,) + best[1])
        return memo[v]
    best = max([run(c, (fn,)) for c in g.direct(fn) & back], default=(0, ()))
    return g.frames[fn][0] + best[0], (fn,) + best[1]


SELFTEST_CI = """graph: { title: "a.c"
node: { title: "/x/a.c:task" label: "task\\na.c:1:1\\n100 bytes (static)" }
node: { title: "mid" label: "mid\\na.c:2:1\\n200 bytes (static)" }
node: { title: "leaf" label: "leaf\\na.c:3:1\\n50 bytes (static)" }
node: { title: "/x/a.c:cb" label: "cb\\na.c:5:1\\n400 bytes (static)" }
node: { title: "dyn" label: "dyn\\na.c:4:1\\n16 bytes (dynamic)" }
edge: { sourcename: "/x/a.c:task" targetname: "mid" label: "" }
edge: { sourcename: "mid" targetname: "leaf" label: "" }
edge: { sourcename: "mid" targetname: "memcpy" label: "" }
edge: { sourcename: "mid" targetname: "__indirect_call" label: "" }
}
"""


def selftest_stale(base):
    """How many of the checks fail that a level whose function is gone is a named FAIL in `check` and is found at its source."""
    def failed(ok, what):
        print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
        return not ok
    with tempfile.TemporaryDirectory() as build, tempfile.TemporaryDirectory() as engine:
        (Path(build) / "a.c.ci").write_text(SELFTEST_CI)
        (Path(engine) / "lumilang.c").write_text("static int kept(int x)\n{\n")
        gone = {"lumilang.c:kept": {}, "lumilang.c:gone": {}, "cJSON_Delete": {}}
        stale = stale_levels(json.loads(CONFIG.read_text()).get("levels", {}))
        return (failed(check(build, None, None, {**base, "levels": {"gone": {"depth": 4, "bytes": 999}}}) == 1,
                       "a level whose function the build graph lacks fails by name instead of raising")
                + failed(stale_levels(gone, Path(engine)) == ["lumilang.c:gone"],
                         "a lumilang.c level the engine no longer defines is named; one it defines and a third party's are not")
                + failed(not stale, f"the lumilang.c levels of stackbound.json that the engine no longer defines: {stale}"))


def selftest_resync():
    """A sweep off by a pad byte after a jump reads a call that is not there; a branch into the middle of an instruction
    shows it, and only straight after a jump or a return."""
    block = ["  f0:\tbeqz\ta2, 104 <f+0x14>", "  100:\tj\t110 <f+0x20>", "  103:\taddx4\ta9, a2, a0",
             "  106:\tcall8\t500 <phantom>", "  109:\tmovi.n\ta15, 0", "  10b:\tmovi.n\ta15, 1", "  110:\tret.n"]
    again = {0x104: [(0x104, "movi", "  104:\tmovi\ta9, 101"), (0x107, "movi.n", "  107:\tmovi.n\ta14, 0"),
                     (0x109, "movi.n", "  109:\tmovi.n\ta15, 0")]}
    bad = 0
    for what, lines, want in (
            ("a call decoded out of step after a jump is not read", block, False),
            ("the same call with no branch into the instruction is read", block[1:], True),
            ("and with the jump gone, so is a call read from bytes the branch does not enter", [block[0], *block[2:]], True)):
        entry = [None, set(), False, "f"]
        for line in resynced(lines, "f", lambda start: again.get(start, [])):
            elf_line(entry, {}, line)
        got = "phantom" in entry[1]
        bad += got != want
        print(f"  {'ok  ' if got == want else 'FAIL'}  {what}")
    return bad


def selftest_cache(base):
    """How many of the checks fail that a compiled object without its .ci, or with an older one, fails `check`."""
    bad = 0
    with tempfile.TemporaryDirectory() as build:
        directory = Path(build)
        (directory / "compile_commands.json").write_text(json.dumps([{
            "directory": build, "file": f"{name}.c", "command": f"cc -fcallgraph-info=su -o {name}.c.obj -c {name}.c"}
            for name in ("a", "b")]))
        (directory / "a.c.ci").write_text(SELFTEST_CI)
        (directory / "b.c.ci").write_text("graph: {\n}\n")
        for name in ("a", "b"):
            (directory / f"{name}.c.obj").write_bytes(b"")
        (directory / ".ninja_log").write_text("# ninja log v5\n0\t30000\t0\tb.c.obj\t0\n")   # a 30 s compile
        now = os.path.getmtime(directory / "b.c.obj")
        for what, ci_age, want in (
                ("a .ci written while its object compiled is read", 31, 0),
                ("a .ci older than its object's compile fails", 33, 2)):
            os.utime(directory / "b.c.ci", (now - ci_age, now - ci_age))
            got = check(os.path.relpath(build), None, None, base)   # relative, as CI names it
            bad += got != want
            print(f"  {'ok  ' if got == want else 'FAIL'}  {what}")
        (directory / "b.c.ci").unlink()
        got = check(build, None, None, base)
        bad += got != 2
        print(f"  {'ok  ' if got == 2 else 'FAIL'}  an object compiled for a call graph with no .ci fails")
    return bad


def selftest():
    base = {"context_bytes": 10, "margin": 0.25,
            "tasks": {"t": {"stack": 1000, "root": "a.c:task"}},
            "indirect": {"mid": ["a.c:cb"]}, "bound": {"memcpy": {"bytes": 32, "why": "ROM"}}}
    cases = [
        ("bounded: 100+200+400+10 = 710 fits 750", base, 0),
        ("too small a stack fails", {**base, "tasks": {"t": {"stack": 900, "root": "a.c:task"}}}, 1),
        ("an unresolved indirect call fails", {**base, "indirect": {}}, 1),
        ("a callee with no frame and no bound fails", {**base, "bound": {}}, 1),
        ("a dynamic frame fails", {**base, "tasks": {"t": {"stack": 1000, "root": "dyn"}}}, 1),
        ("a PSRAM task that reaches no flash passes", {**base, "tasks": {"t": {"stack": 1000, "root": "a.c:task", "psram": True}}}, 0),
        ("a PSRAM task whose indirect call can reach NVS fails",
         {**base, "tasks": {"t": {"stack": 1000, "root": "a.c:task", "psram": True}}, "indirect": {"mid": ["a.c:cb", "nvs_commit"]},
          "bound": {"memcpy": {"bytes": 32, "why": "ROM"}, "nvs_commit": {"bytes": 64, "why": "fixture"}}}, 1),
        ("a chain step that is not a call fails",
         {**base, "tasks": {"t": {"stack": 5000, "chain": ["leaf"], "root": "mid"}}}, 1),
    ]
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "a.c.ci").write_text(SELFTEST_CI)
        rec = SELFTEST_CI.replace('edge: { sourcename: "mid" targetname: "leaf" label: "" }',
                                  'edge: { sourcename: "mid" targetname: "leaf" label: "" }\n'
                                  'edge: { sourcename: "leaf" targetname: "mid" label: "" }')
        bad = 0
        for what, cfg, want in cases:
            got = check(d, None, None, cfg)
            bad += got != want
            print(f"  {'ok  ' if got == want else 'FAIL'}  {what}")
        with tempfile.TemporaryDirectory() as d2:
            (Path(d2) / "a.c.ci").write_text(rec)
            got = check(d2, None, None, base)
            bad += got != 1
            print(f"  {'ok  ' if got == 1 else 'FAIL'}  recursion fails")
            got = check(d2, None, None, {**base, "reentry": {"mid": "declared"}})
            bad += got != 0
            print(f"  {'ok  ' if got == 0 else 'FAIL'}  a declared re-entry is cut, and only that")
            # a level of mid's recursion is mid 200 + leaf 50
            for budget, want in ((250, 0), (249, 1)):
                got = check(d2, None, None, {**base, "reentry": {"mid": "declared"},
                                             "levels": {"mid": {"depth": 4, "bytes": budget}}})
                bad += got != want
                print(f"  {'ok  ' if got == want else 'FAIL'}  a level of 250 B against a budget of {budget}")
            for budget, want in ((200, 0), (199, 1)):   # leaf re-enters once: not a part of mid's level, which is mid alone
                got = check(d2, None, None, {**base, "reentry": {"mid": "declared", "leaf": "declared"},
                                             "levels": {"mid": {"depth": 4, "bytes": budget}}})
                bad += got != want
                print(f"  {'ok  ' if got == want else 'FAIL'}  a level without its re-entered function, 200 B against a budget of {budget}")
            # task 100 + 3 x mid 200 + 2 x leaf 50 + cb 400 + context 10 = 1210
            deep = {**base, "recursion": {"mid": {"depth": 3, "why": "declared"}}}
            for stack, want, what in ((1620, 0, "a declared depth is counted: 1210 fits 1215"),
                                      (1600, 1, "and its frames all count: 1210 is over 1200")):
                got = check(d2, None, None, {**deep, "tasks": {"t": {"stack": stack, "root": "a.c:task"}}})
                bad += got != want
                print(f"  {'ok  ' if got == want else 'FAIL'}  {what}")
        with tempfile.TemporaryDirectory() as d3:   # the recursing graph left by another build, and this one's
            (Path(d3) / "stale.c.ci").write_text(rec)
            (Path(d3) / "a.c.ci").write_text(SELFTEST_CI)
            (Path(d3) / "compile_commands.json").write_text(json.dumps([{
                "directory": d3, "file": "a.c", "command": "cc -fcallgraph-info=su -o a.c.obj -c a.c"}]))
            got = check(d3, None, None, base)
            bad += got != 0
            print(f"  {'ok  ' if got == 0 else 'FAIL'}  a .ci no compile of this build wrote is not read")
        bad += selftest_cache(base)
    bad += selftest_stale(base)
    bad += selftest_resync()
    print("stackbound selftest:", "FAIL" if bad else "ok")
    return 1 if bad else 0


def todo(build, elf, objdump, cfg):
    """Everything a task's tree reaches that stackbound.json would have to answer."""
    g = graph(build, elf, objdump, cfg)
    if g is None:
        return 2
    for name, task in cfg["tasks"].items():
        seen, stack, need = set(), [g.resolve(task["root"])], set()
        while stack:
            fn = stack.pop()
            if fn in seen:
                continue
            seen.add(fn)
            try:
                stack += list(g.frame(fn)[1])
            except Unbounded as e:
                need.add(str(e))
                stack += list(g.direct(fn))   # what it calls directly still needs answering
        print(f"{name}: {len(seen)} functions, {len(need)} to answer")
        for n in sorted(need):
            print("   ", n)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["check", "show", "todo", "selftest"])
    ap.add_argument("build", nargs="?")
    ap.add_argument("task", nargs="?")
    ap.add_argument("--elf")
    ap.add_argument("--objdump", default="xtensa-esp32s3-elf-objdump")
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest()
    cfg = json.loads(CONFIG.read_text())
    elf = a.elf or next(iter(Path(a.build).glob("*.elf")), None)
    if a.cmd == "todo":
        return todo(a.build, elf, a.objdump, cfg)
    return check(a.build, elf, a.objdump, cfg, show=a.task if a.cmd == "show" else None)


if __name__ == "__main__":
    sys.exit(main())
