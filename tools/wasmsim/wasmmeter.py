#!/usr/bin/env python3
"""Meter a wasm module: an exact, deterministic instruction count, not a timer.

    wasmmeter.py IN OUT [--scope NAME[:ARG]]...

Every straight-line run of instructions gets one charge at its head -
`meter_count += <instructions in the run>` on an exported mutable i64 global -
so after any call `meter_count` is the number of original wasm instructions
executed, identical on every run and every engine. Block/loop/end/else are
structure and are not counted; the charges themselves are not counted.

A scope wraps a named function so the host sees `meter.enter(scope, arg)`
before and `meter.leave(scope)` after it, reading `meter_count` at each to
attribute a span: `lv_obj_redraw:1` passes its second parameter (the widget)
as `arg`. The wrapper runs uncharged, so scopes never change a count. The
names go in a `meter.scopes` custom section, one per line, in id order. A
records-only module (UI-157, it has `tree_draw`) adds RECORDS_SCOPES to the
default: a record's draw and its @@W line, keyed by the record's index.

Binaryen 123 has a --log-execution pass (function entries and loop heads,
through an import) and no per-block counter, and no wasm rewriting toolkit is
on the lab image; hence this rewriter, on plugin/wasmcheck.py's decoder. It
refuses any opcode that decoder does not know rather than guessing.

@req MEA-3
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "plugin"))
import wasmcheck  # noqa: E402
from wasmcheck import IMM, IMM_FC, leb, skip_imm, wname  # noqa: E402

enc, vec, section = wasmcheck._u, wasmcheck._vec, wasmcheck._sec

# dump_plane_row() runs once per dumped plane line, in order: the plane map.
DEFAULT_SCOPES = ("lumilang_patch", "lv_timer_handler", "lumilang_refresh_now",
                  "tick_bracket", "lv_obj_redraw:1", "dump_plane_row:0", "flush_cb")
RECORDS_SCOPES = ("tree_draw:2", "tree_dump_fields:0")

I32 = 0x7F
PLAIN = set(range(0x45, 0xC5)) | {0x00, 0x01, 0x05, 0x0B, 0x0F, 0x1A, 0x1B, 0xD1}
KNOWN = PLAIN | set(IMM) | {0xFC}
# Control may leave or arrive after these: the next instruction starts a run.
ENDS_RUN = {0x00, 0x03, 0x04, 0x05, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F}
UNCOUNTED = {0x02, 0x03, 0x05, 0x0B}
# Custom sections (0) may sit anywhere; the rest must keep this order.
ORDER = {1: 1, 2: 2, 3: 3, 4: 4, 5: 5, 13: 6, 6: 7, 7: 8, 8: 9, 9: 10, 12: 11, 10: 12, 11: 13}


class Refused(Exception):
    pass


def enc_s(n):
    out = bytearray()
    while True:
        x, n = n & 0x7F, n >> 7
        done = (n == 0 and not x & 0x40) or (n == -1 and x & 0x40)
        out.append(x | (0 if done else 0x80))
        if done:
            return bytes(out)


def decode(b, i, end):
    """(start, opcode, span of a function index or None, next) per instruction."""
    while i < end:
        start, op = i, b[i]
        i += 1
        ref = None
        if op not in KNOWN:
            raise Refused(f"opcode 0x{op:02x} at byte {start} is not one "
                          "plugin/wasmcheck.py decodes")
        if op in (0x10, 0xD2):
            _, j = leb(b, i)
            ref, i = (i, j), j
        elif op == 0xFC:
            sub, i = leb(b, i)
            if sub not in IMM_FC:
                raise Refused(f"unknown 0xFC {sub} at byte {start}")
            i = skip_imm(b, i, IMM_FC[sub])
        else:
            i = skip_imm(b, i, IMM.get(op, ""))
        yield start, op, ref, i


def rewrite(b, i, end, shift, charge):
    """b[i:end] with function indices shifted and, if `charge` is a global
    index, a charge at the head of every straight-line run."""
    insts = list(decode(b, i, end))
    runs, head, n = {}, 0, 0
    for k, (_, op, _, _) in enumerate(insts):
        n += op not in UNCOUNTED
        if op in ENDS_RUN:
            runs[head], head, n = n, k + 1, 0
    runs[head] = n
    out = bytearray()
    for k, (start, _op, ref, nxt) in enumerate(insts):
        if charge is not None and runs.get(k):
            out += b"\x23" + enc(charge) + b"\x42" + enc_s(runs[k]) + b"\x7c\x24" + enc(charge)
        if ref:
            out += b[start:ref[0]] + enc(shift(leb(b, ref[0])[0])) + b[ref[1]:nxt]
        else:
            out += b[start:nxt]
    return bytes(out)


def expr_end(b, i):
    depth = 0
    for _, op, _, nxt in decode(b, i, len(b)):
        depth += op in (0x02, 0x03, 0x04)
        if op == 0x0B:
            if not depth:
                return nxt
            depth -= 1
    raise Refused("unterminated constant expression")


def sections(data):
    """(id, body) per section, with an empty import, global and export
    section added where the module has none."""
    have = list(wasmcheck.sections(data))
    ids = {sid for sid, _ in have}
    todo = sorted((s for s in (2, 6, 7) if s not in ids), key=ORDER.get)
    out = []
    for sid, body in have:
        while todo and sid and ORDER[todo[0]] < ORDER[sid]:
            out.append((todo.pop(0), b"\x00"))
        out.append((sid, body))
    return out + [(s, b"\x00") for s in todo]


def func_types(types_body, funcs_body):
    """(params per type, type index per defined function)."""
    n, i = leb(types_body, 0)
    params = []
    for _ in range(n):
        if types_body[i] != 0x60:
            raise Refused("type section holds a non-function type")
        pn, i = leb(types_body, i + 1)
        params.append(list(types_body[i:i + pn]))
        rn, i = leb(types_body, i + pn)
        i += rn
    n, i = leb(funcs_body, 0)
    funcs = []
    for _ in range(n):
        t, i = leb(funcs_body, i)
        funcs.append(t)
    return params, funcs


def func_names(secs):
    for sid, body in secs:
        if sid or wname(body, 0)[0] != "name":
            continue
        i = wname(body, 0)[1]
        while i < len(body):
            size, j = leb(body, i + 1)
            if body[i] == 1:
                n, j = leb(body, j)
                names = {}
                for _ in range(n):
                    idx, j = leb(body, j)
                    names[idx], j = wname(body, j)
                return names
            i = j + size
    raise Refused("no name section - meter the unstripped module")


def resolve_scopes(secs, specs):
    by_name = {}
    for idx, nm in func_names(secs).items():
        by_name.setdefault(nm, []).append(idx)
    out = []
    for spec in specs:
        nm, _, arg = spec.partition(":")
        hits = by_name.get(nm, [])
        if len(hits) != 1:
            raise Refused(f"scope {nm!r} names {len(hits)} functions, not one")
        out.append((nm, hits[0], int(arg) if arg else None))
    return out


def default_scopes(module_sections):
    """DEFAULT_SCOPES, with RECORDS_SCOPES for a records-only module."""
    return DEFAULT_SCOPES + (RECORDS_SCOPES if "tree_draw" in func_names(module_sections).values() else ())


def meter(data, wanted=None):
    """The metered twin of `data`, and the scope names in id order; `wanted` (NAME[:ARG] each) None: default_scopes()."""
    secs = sections(data)
    body = dict(secs)
    kinds = [k for _, _, k in wasmcheck.imports(body[2])]
    n_imp_f, n_imp_g = kinds.count(0), kinds.count(3)
    params, ftypes = func_types(body[1], body[3])
    scopes = resolve_scopes(secs, wanted or default_scopes(secs))
    n_types = leb(body[1], 0)[0]
    g_count = n_imp_g + leb(body[6], 0)[0]

    def shift(idx):
        return idx + 2 if idx >= n_imp_f else idx

    def grow(b, extra):
        n, i = leb(b, 0)
        return enc(n + len(extra)) + b[i:] + b"".join(extra)

    def meter_import(field, t):
        return wasmcheck._name("meter") + wasmcheck._name(field) + b"\x00" + enc(t)

    edit = {
        1: lambda b: grow(b, [bytes([0x60, 2, I32, I32, 0]), bytes([0x60, 1, I32, 0])]),
        2: lambda b: grow(b, [meter_import("enter", n_types),
                              meter_import("leave", n_types + 1)]),
        3: lambda b: grow(b, [enc(ftypes[o - n_imp_f]) for o in sorted(s[1] for s in scopes)]),
        6: lambda b: rewrite_globals(b, shift) + b"\x7e\x01\x42\x00\x0b",
        7: lambda b: rewrite_exports(b, shift) + enc(11) + b"meter_count\x03" + enc(g_count),
        8: lambda b: enc(shift(leb(b, 0)[0])),
        9: lambda b: rewrite_elems(b, shift),
        10: lambda b: rewrite_code(b, params, ftypes, n_imp_f, scopes, shift, g_count),
    }
    out = bytearray(data[:8])
    for sid, b in secs:
        if sid or wname(b, 0)[0] == "target_features":
            out += section(sid, edit.get(sid, bytes)(b))
    names = "\n".join(nm for nm, _, _ in scopes)
    out += section(0, wasmcheck._name("meter.scopes") + names.encode())
    return bytes(out), [nm for nm, _, _ in scopes]


def rewrite_globals(b, shift):
    """The vector, its count raised by one for the global appended after it."""
    n, i = leb(b, 0)
    out = bytearray(enc(n + 1))
    for _ in range(n):
        end = expr_end(b, i + 2)
        out += b[i:i + 2] + rewrite(b, i + 2, end, shift, None)
        i = end
    return bytes(out)


def rewrite_exports(b, shift):
    n, i = leb(b, 0)
    out = bytearray(enc(n + 1))
    for _ in range(n):
        _, j = wname(b, i)
        kind = b[j]
        idx, k = leb(b, j + 1)
        out += b[i:j + 1] + enc(shift(idx) if kind == 0 else idx)
        i = k
    return bytes(out)


def rewrite_elems(b, shift):
    n, i = leb(b, 0)
    segs = []
    for _ in range(n):
        s = i
        flag, i = leb(b, i)
        if flag not in (0, 1, 2, 3):
            raise Refused(f"element segment form {flag} (expressions) is not handled")
        if flag == 2:
            _, i = leb(b, i)
        if flag in (0, 2):
            i = expr_end(b, i)
        i += flag in (1, 2, 3)
        head = b[s:i]
        cnt, i = leb(b, i)
        idxs = []
        for _ in range(cnt):
            f, i = leb(b, i)
            idxs.append(enc(shift(f)))
        segs.append(head + vec(idxs))
    return vec(segs)


def wrapper(sid, arg, nparams, target, enter):
    """enter(sid, arg); target(params...); leave(sid) - uncharged."""
    w = bytearray(b"\x00\x41" + enc_s(sid))
    w += (b"\x20" + enc(arg)) if arg is not None else b"\x41\x00"
    w += b"\x10" + enc(enter)
    for p in range(nparams):
        w += b"\x20" + enc(p)
    w += b"\x10" + enc(target) + b"\x41" + enc_s(sid) + b"\x10" + enc(enter + 1) + b"\x0b"
    return bytes(w)


def rewrite_code(b, params, ftypes, n_imp_f, scopes, shift, g_count):
    n, i = leb(b, 0)
    scoped = {old - n_imp_f: (sid, arg) for sid, (_, old, arg) in enumerate(scopes)}
    bodies, moved = [], []
    for fi in range(n):
        size, j = leb(b, i)
        z, i = j + size, j + size
        nl, k = leb(b, j)
        for _ in range(nl):
            k = leb(b, k)[1] + 1
        body = b[j:k] + rewrite(b, k, z, shift, g_count)
        if fi in scoped:
            sid, arg = scoped[fi]
            ps = params[ftypes[fi]]
            if arg is not None and (arg >= len(ps) or ps[arg] != I32):
                raise Refused(f"scope {scopes[sid][0]}: parameter {arg} is not an i32")
            moved.append(body)
            body = wrapper(sid, arg, len(ps), n_imp_f + 1 + n + len(moved), n_imp_f)
        bodies.append(enc(len(body)) + body)
    return vec(bodies + [enc(len(m)) + m for m in moved])


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inp", help="an unstripped module (scopes are found by name)")
    ap.add_argument("out")
    ap.add_argument("--scope", action="append",
                    help="NAME[:ARG] to wrap, repeatable; default "
                         + " ".join(DEFAULT_SCOPES) + ", and in a records-only module " + " ".join(RECORDS_SCOPES))
    a = ap.parse_args(argv)
    try:
        out, names = meter(Path(a.inp).read_bytes(), tuple(a.scope or ()))
    except Refused as e:
        print(f"wasmmeter: refused: {e}", file=sys.stderr)
        return 2
    Path(a.out).write_bytes(out)
    print(f"wasmmeter: {a.out} {len(out):,} B, scopes {' '.join(names)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
