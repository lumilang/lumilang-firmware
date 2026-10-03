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
and so is recursion and a frame GCC calls dynamic. A task passes when
chain + subtree + the interrupt context frame fits its stack with `margin` to
spare. @req UI-90 @req DEV-21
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

NODE = re.compile(r'node: \{ title: "([^"]+)" label: "([^"]*)"')
EDGE = re.compile(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"')
FRAME = re.compile(r'\\n(\d+) bytes \((\w+(?:,\w+)*)\)')
INDIRECT = "__indirect_call"


class Unbounded(Exception):
    pass


def base(title):
    """A GCC clone (`f$constprop$0`, `f$isra$0`, `f$part$0`) under its own name."""
    return title.split("$", 1)[0]


def load_ci(build):
    """{title: (bytes, qualifier)} and {title: set(callees)} over every .ci."""
    frames, calls = {}, {}
    for ci in Path(build).rglob("*.ci"):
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


def load_elf(elf, objdump):
    """{name: (entry bytes, set(direct callees), has an unresolved callx)} from the disassembly.

    A `callx` through a register last loaded by `l32r` from a literal that names
    a symbol is a direct call by another spelling (a far call, often into ROM);
    any other `callx` is indirect and stackbound.json must say where it goes."""
    if not elf:
        return {}
    out = subprocess.run([objdump, "-d", "--no-show-raw-insn", str(elf)],
                         capture_output=True, text=True, check=True).stdout
    fns, cur, lit = {}, None, {}
    for line in out.splitlines():
        m = re.match(r"^[0-9a-f]+ <([^>]+)>:$", line)
        if m:
            cur, lit = m.group(1), {}
            fns[cur] = [None, set(), False]
            continue
        if cur is None:
            continue
        m = re.search(r"\sentry\s+a1, (\d+)", line)
        if m and fns[cur][0] is None:
            fns[cur][0] = int(m.group(1))
        m = re.search(r"\sl32r\s+(a\d+), .*\([0-9a-f]+ <([^>+]+)>\)", line)
        if m:
            lit[m.group(1)] = m.group(2)
            continue
        m = re.search(r"\scall(?:4|8|12)\s+[0-9a-f]+ <([^>+]+)>", line)
        if m:
            fns[cur][1].add(m.group(1))
        m = re.search(r"\scallx(?:4|8|12)\s+(a\d+)", line)
        if m:
            if m.group(1) in lit:
                fns[cur][1].add(lit[m.group(1)])
            else:
                fns[cur][2] = True
        m = re.match(r"^\s*[0-9a-f]+:\s+\S+\s+(a\d+)", line)
        if m and m.group(1) in lit:
            del lit[m.group(1)]   # the register was written by something else
    return {k: (v[0], v[1], v[2]) for k, v in fns.items() if v[0] is not None}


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
        # count both.
        out |= {base(c).split(":")[-1] for c in out
                if ":" in c and base(c).split(":")[-1] in self.frames}
        cut = self.cfg.get("cut", {}).get(self.short(fn), {}).get("calls", [])
        return {c for c in out if self.short(c) not in cut}

    def indirect(self, fn):
        targets = self.cfg.get("indirect", {}).get(self.short(fn))
        if isinstance(targets, dict):
            targets = targets["to"]
        if targets is None:
            raise Unbounded(f"{self.short(fn)} makes an indirect call stackbound.json does not resolve")
        # "?name": a target this image may not link (a module composed out).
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

    def worst(self, fn, path=(), ctx=(frozenset(), frozenset())):
        """(bytes, deepest path, every function below) of fn's subtree.

        ctx is what the path above has set: the `reentry` functions it is
        already in (a call back into one from its own subtree is dropped), and
        the `via` narrowings in force (snprintf's vfprintf writes to a string,
        never to stdout). A cached subtree is reused only if it does not reach
        back into the current path, so the cache cannot hide a cycle."""
        if fn in path:
            raise Unbounded("recursion: " + " -> ".join(self.short(p) for p in path + (fn,)))
        inside, via = ctx
        me = self.short(fn)
        if me in self.cfg.get("reentry", {}):
            inside = inside | {me}
        for callee, targets in self.cfg.get("via", {}).get(me, {}).items():
            via = via | {(callee, tuple(targets))}
        key = (fn, inside, via)
        if key in self.memo:
            got = self.memo[key]
            loop = got[2] & set(path)
            if loop:
                raise Unbounded(f"recursion: {self.short(fn)} reaches back to "
                                + ", ".join(sorted(self.short(p) for p in loop)))
            return got
        narrowed = dict(via).get(me)
        if narrowed is not None:
            own = self.frame(fn)[0]
            callees = {c for c in self.frame(fn)[1] if c not in self.indirect(fn)}
            callees |= {self.resolve(t) for t in narrowed}
        else:
            own, callees = self.frame(fn)
        best, best_path, below = 0, (), set()
        for c in sorted(callees):
            if self.short(c) in inside:
                continue
            n, p, sub = self.worst(c, path + (fn,), (inside, via))
            below |= sub | {c}
            if n > best:
                best, best_path = n, p
        self.memo[key] = (own + best, (fn,) + best_path, frozenset(below))
        return self.memo[key]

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
    sub, path, _ = g.worst(root)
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


def rom_elf(cfg):
    d = os.environ.get("ESP_ROM_ELF_DIR")
    return Path(d) / cfg["rom_elf"] if d and cfg.get("rom_elf") else None


def missing_ci(build):
    """C and C++ sources compiled for a call graph whose .ci is not there: an
    object restored from a compiler cache writes none."""
    db = Path(build) / "compile_commands.json"
    out = []
    for e in json.loads(db.read_text()) if db.exists() else []:
        cmd = e.get("command", "")
        m = re.search(r" -o (\S+)", cmd)
        if "-fcallgraph-info" not in cmd or not m or e["file"].endswith((".S", ".s")):
            continue
        obj = Path(e["directory"]) / m.group(1)
        if not obj.with_suffix(".ci").exists():
            out.append(e["file"])
    return out


def graph(build, elf, objdump, cfg):
    """The build's call graph with the ELFs behind it, or None having said why."""
    frames, calls = load_ci(build)
    if not frames:
        print(f"stackbound: no .ci files under {build} - build it with PANEL_STACK_GRAPH=1")
        return None
    missing = missing_ci(build)
    if missing:
        print(f"stackbound: {len(missing)} objects have no .ci (first: {missing[0]}) - "
              "built through a compiler cache? A cache hit writes none")
        return None
    rom = rom_elf(cfg)
    if cfg.get("rom_elf") and not (rom and rom.exists()):
        print(f"stackbound: no ROM ELF ({cfg['rom_elf']}) - run under IDF's export.sh")
        return None
    code = {**load_elf(rom, objdump), **load_elf(elf, objdump)}
    return Graph(frames, calls, code, cfg, rom_aliases(cfg))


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
    return 1 if bad else 0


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
