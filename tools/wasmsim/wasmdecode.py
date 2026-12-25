"""The WebAssembly binary decoder and encoders wasmmeter.py rewrites a module with.

@req MEA-3
"""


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
