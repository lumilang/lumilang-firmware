#!/usr/bin/env python3
"""Symbolise and difference the -finstrument-functions traces.

    python3 panel/test/lumilangprof/report.py <binary> <trace_lo> <n_lo> \
                                           <trace_hi> <n_hi> [--top N]

Two traces at two loop counts, because the interesting number is the *steady
state*: the first render of a document is not like the ones after it (there is
no previous screen to delete, lumilang_max_nodes() caches its ceiling on first
use), and a process also starts up, reads two files and boots the fake LVGL.
Subtracting a short run from a long one cancels all of it exactly, and what is
left is (n_hi - n_lo) renders of nothing but renders. Every per-render figure
this prints is that difference divided by (n_hi - n_lo).

Names come from `nm` on the binary, which sees `static` functions - and almost
all of lumilang.c is static, so a symbol table that did not would answer "who
calls cJSON_GetObjectItem" with a shrug.
"""
import re
import subprocess
import sys
from pathlib import Path


def symbols(binary):
    out = subprocess.run(["nm", "-n", "--defined-only", str(binary)],
                         capture_output=True, text=True, check=True).stdout
    syms = []
    for line in out.splitlines():
        m = re.match(r'^([0-9a-fA-F]+)\s+([tTwW])\s+(\S+)$', line)
        if m:
            syms.append((int(m.group(1), 16), m.group(3)))
    return syms


def name_of(syms, addr):
    lo, hi = 0, len(syms) - 1
    best = None
    while lo <= hi:
        mid = (lo + hi) // 2
        if syms[mid][0] <= addr:
            best = syms[mid][1]
            lo = mid + 1
        else:
            hi = mid - 1
    return best or f"{addr:#x}"


# The `#` lines trace.c writes above the rows, and which of them are data.
#
#   # -finstrument-functions trace          banner, prose
#   # selfcost_ns_per_call 41.20            one pair
#   # events 8137422  stack_overflow 0      TWO pairs on one line
#   # addr calls incl_ns excl_ns            column header, four field names
#
# Only the middle two are metadata. This used to take `parts[0], parts[1]` and
# stop, which read the first pair of a line and dropped the rest - so
# `stack_overflow` was never recorded and `report.py` could not have reported
# an overflowed stack even in principle. The same one-pair rule also recorded
# the banner as `-finstrument-functions -> trace` and the column header as
# `addr -> calls`, two entries that are not metadata at all.
#
# So: walk the whole line in pairs, and reject the two lines that are not
# key/value at all. A key here is always a bare identifier, which is what
# separates `events` from `-finstrument-functions`; the column header is
# rejected by name, because `addr calls incl_ns excl_ns` is four identifiers
# and no rule about shape can tell it from two pairs.
COLUMN_HEADER = ("addr", "calls", "incl_ns", "excl_ns")


def read(path):
    rows, meta = {}, {}
    for line in Path(path).read_text().splitlines():
        if line.startswith("#"):
            parts = line[1:].split()
            if tuple(parts) != COLUMN_HEADER and len(parts) % 2 == 0:
                for k, v in zip(parts[::2], parts[1::2]):
                    if k.replace("_", "").isalnum():
                        meta[k] = v
            continue
        a, c, i, e = line.split()
        rows[int(a, 16)] = (int(c), int(i), int(e))
    return rows, meta


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    top = 25
    for a in sys.argv[1:]:
        if a.startswith("--top="):
            top = int(a.split("=", 1)[1])
    binary, lo_path, n_lo, hi_path, n_hi = args[0], args[1], int(args[2]), args[3], int(args[4])
    syms = symbols(binary)
    lo, lo_meta = read(lo_path)
    hi, meta = read(hi_path)
    n = n_hi - n_lo
    if n <= 0:
        sys.exit("report.py: n_hi must exceed n_lo")

    rows = []
    for addr, (c, i, e) in hi.items():
        c0, i0, e0 = lo.get(addr, (0, 0, 0))
        dc, di, de = c - c0, i - i0, e - e0
        if dc <= 0:
            continue
        rows.append((name_of(syms, addr), dc / n, di / n, de / n))

    self_ns = float(meta.get("selfcost_ns_per_call", "0"))
    tot_calls = sum(r[1] for r in rows)
    tot_excl = sum(r[3] for r in rows)
    print(f"# {n} renders differenced ({n_hi} - {n_lo}); binary {binary}")
    print(f"# tracer self-cost {self_ns:.1f} ns per traced call; "
          f"{tot_calls:.1f} traced calls/render => "
          f"{tot_calls * self_ns / 1000:.1f} us/render of tracer, "
          f"{tot_excl / 1000:.1f} us/render measured exclusive")

    # Parsing stack_overflow and then not saying it would be the same bug in a
    # different place. trace.c raises it when a call nests deeper than MAXDEP,
    # and past that depth exits are dropped - so incl_ns and excl_ns below are
    # understated by an unknown amount. That is not a caveat to bury.
    if "1" in (meta.get("stack_overflow"), lo_meta.get("stack_overflow")):
        print("# WARNING stack_overflow was set: the tracer ran out of shadow "
              "stack (MAXDEP)")
        print("#         and dropped exits past that depth. Call counts still "
              "hold; the")
        print("#         incl/excl times below are understated. Raise MAXDEP "
              "and re-run.")

    print()
    print(f"{'function':<34}{'calls/rndr':>11}{'incl us':>10}{'excl us':>10}"
          f"{'excl-tracer us':>16}")
    for name, c, i, e in sorted(rows, key=lambda r: -r[3])[:top]:
        print(f"{name:<34}{c:>11.1f}{i / 1000:>10.2f}{e / 1000:>10.2f}"
              f"{(e - c * self_ns) / 1000:>16.2f}")
    print()
    print("by call count")
    for name, c, i, e in sorted(rows, key=lambda r: -r[1])[:top]:
        print(f"{name:<34}{c:>11.1f}{i / 1000:>10.2f}{e / 1000:>10.2f}")


if __name__ == "__main__":
    main()
