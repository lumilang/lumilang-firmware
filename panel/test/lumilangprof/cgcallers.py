#!/usr/bin/env python3
"""Who calls FUNC, and how often, out of a callgrind profile.

    python3 panel/test/lumilangprof/cgcallers.py <callgrind-out> <func> <renders>

callgrind_annotate --tree=caller already prints this, but it prints it for
every function in the profile and it prints call *counts* in the same column
as instruction counts, so reading one function's callers out of it by eye is
error-prone. This pulls out the one block asked for and divides the counts by
the number of renders the profile covers, which is the number the report
quotes.
"""
import re
import subprocess
import sys


def main():
    out_file, func, renders = sys.argv[1], sys.argv[2], int(sys.argv[3])
    txt = subprocess.run(
        ["callgrind_annotate", "--threshold=99", "--tree=caller", out_file],
        capture_output=True, text=True, check=True).stdout.splitlines()

    # The block for a function is the run of "<" caller lines immediately above
    # the "*" self line that names it.
    marks = [n for n, l in enumerate(txt)
             if re.search(r"\)  \*  .*:%s \[" % re.escape(func), l)]
    if not marks:
        sys.exit(f"cgcallers: {func} is not in {out_file}")
    n = marks[0] - 1
    block = []
    while n >= 0 and txt[n].strip():
        block.append(txt[n])
        n -= 1

    rows, total = [], 0
    for line in block:
        m = re.search(r"<\s+(\S+):(\S+) \(([\d,]+)x\)", line)
        if not m:
            continue
        calls = int(m.group(3).replace(",", ""))
        rows.append((m.group(1).split("/")[-1], m.group(2), calls))
        total += calls

    print(f"callers of {func} in {out_file} ({renders} renders)")
    print(f"{'caller':<32}{'file':<12}{'calls/render':>13}{'share':>8}")
    for src, name, c in sorted(rows, key=lambda r: -r[2]):
        print(f"{name:<32}{src:<12}{c / renders:>13.1f}"
              f"{100.0 * c / total:>7.1f}%")
    print(f"{'TOTAL':<32}{'':<12}{total / renders:>13.1f}{100.0:>7.1f}%")


if __name__ == "__main__":
    main()
