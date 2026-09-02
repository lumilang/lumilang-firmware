#!/usr/bin/env python3
"""
Refuse a module whose linear memory can grow.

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

Usage: wasmcheck.py MODULE.wasm
"""
import argparse
import sys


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


def memories(body):
    n, i = leb(body, 0)
    out = []
    for _ in range(n):
        flags = body[i]
        i += 1
        lo, i = leb(body, i)
        hi = None
        if flags & 1:
            hi, i = leb(body, i)
        out.append((lo, hi))
    return out


def imports_memory(body):
    n, i = leb(body, 0)
    for _ in range(n):
        ln, i = leb(body, i)
        i += ln
        ln, i = leb(body, i)
        i += ln
        kind = body[i]
        i += 1
        if kind == 0:            # function: type index
            _, i = leb(body, i)
        elif kind == 1:          # table: reftype, limits
            i += 1
            flags = body[i]
            i += 1
            _, i = leb(body, i)
            if flags & 1:
                _, i = leb(body, i)
        elif kind == 2:          # memory
            return True
        elif kind == 3:          # global: valtype, mut
            i += 2
    return False


def exports(body):
    n, i = leb(body, 0)
    names = set()
    for _ in range(n):
        ln, i = leb(body, i)
        names.add(body[i:i + ln].decode("utf-8", "replace"))
        i += ln
        i += 1                   # kind
        _, i = leb(body, i)      # index
    return names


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


def scan_code(body):
    """The memory instructions a code section uses, or a problem string."""
    used = set()
    n, i = leb(body, 0)
    for _ in range(n):
        size, i = leb(body, i)
        end = i + size
        nlocals, i = leb(body, i)
        for _ in range(nlocals):
            _, i = leb(body, i)
            i += 1
        while i < end:
            op = body[i]
            i += 1
            if op == 0x3F:
                used.add("memory.size")
            elif op == 0x40:
                used.add("memory.grow")
            if op == 0xFC:
                sub, i = leb(body, i)
                if sub not in IMM_FC:
                    return None, f"unknown 0xFC {sub} at code offset {i}"
                i = skip_imm(body, i, IMM_FC[sub])
            elif op in (0xFD, 0xFE):
                return None, f"opcode 0x{op:02X} at code offset {i}; SIMD and " \
                             "atomics are not something this decoder knows"
            elif op > 0xD2 or (0xC5 <= op < 0xD0) or 0x1D <= op < 0x20 \
                    or 0x12 <= op < 0x1A or 0x27 == op or 0x06 <= op < 0x0B:
                return None, f"unknown opcode 0x{op:02X} at code offset {i}"
            else:
                i = skip_imm(body, i, IMM.get(op, ""))
        if i != end:
            return None, f"function body misdecoded, ended at {i} not {end}"
    return used, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("module")
    a = ap.parse_args()
    buf = open(a.module, "rb").read()
    problems = []
    mems = []
    names = set()
    used = set()
    for sid, body in sections(buf):
        if sid == 2 and imports_memory(body):
            problems.append("imports its memory; a hosted module owns one")
        elif sid == 5:
            mems = memories(body)
        elif sid == 7:
            names = exports(body)
        elif sid == 10:
            used, err = scan_code(body)
            if err:
                problems.append(f"code could not be decoded: {err}")
                used = set()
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
    for want in ("__heap_base", "__data_end", "__stack_pointer"):
        if want not in names:
            problems.append(f"does not export {want}; add -Wl,--export={want}")
    for op in sorted(used):
        problems.append(f"uses {op}; the runtime will not shrink a memory "
                        "the module can measure or grow")
    if problems:
        print(f"wasmcheck: {a.module}", file=sys.stderr)
        for p in problems:
            print(f"  - {p}", file=sys.stderr)
        sys.exit(1)
    print(f"wasmcheck: {a.module}: one fixed memory of {mems[0][0]} page(s), "
          f"aux globals exported, no memory.grow")


if __name__ == "__main__":
    main()
