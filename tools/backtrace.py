#!/usr/bin/env python3
"""backtrace.py - decode a panel fault's addresses against the ELF that crashed.

    python3 tools/backtrace.py <elf> <addresses or the up/log line>
    python3 tools/backtrace.py build/panel.elf 'fault: {"reset":4,"fault":{...}}'
    python3 tools/backtrace.py build/panel.elf 0x42012345 0x42001234:0x3fc9a0b0

Prints one `0xADDR function:file:line` per address (inlined callers indented
under it), through the cross addr2line the ELF's machine needs. A fault line
names the ELF's SHA-256 prefix (`elf`); a different ELF is refused, since its
addresses would decode to plausible nonsense (`--force` to decode anyway).
On RISC-V the line says `"scan":true`: entries after the first two are code
addresses found on the stack, not an unwound chain. @req DEV-21
"""

import argparse
import glob
import hashlib
import json
import re
import shutil
import subprocess
import sys

ADDR = re.compile(r"0x[0-9a-fA-F]{8}(?::0x[0-9a-fA-F]+)?")
TOOLS = {
    94: ("xtensa-esp32s3-elf-addr2line", "xtensa-esp-elf-addr2line"),
    243: ("riscv32-esp-elf-addr2line",),
}


def parse(text):
    """(addresses, elf sha prefix or None) out of a fault line, a JSON object or loose addresses."""
    brace = text.find("{")
    if brace >= 0:
        try:
            doc = json.loads(text[brace:])
        except ValueError:
            doc = None
        if isinstance(doc, dict):
            fault = doc.get("fault", doc)
            if isinstance(fault, dict) and fault.get("bt"):
                return [int(a, 16) for a in fault["bt"]], fault.get("elf") or None
    return [int(m.group(0).split(":")[0], 16) for m in ADDR.finditer(text)], None


def machine(elf):
    with open(elf, "rb") as f:
        head = f.read(20)
    if head[:4] != b"\x7fELF":
        sys.exit(f"backtrace: {elf} is not an ELF file")
    return int.from_bytes(head[18:20], "little")


def addr2line(mach, given):
    if given:
        return given
    for name in TOOLS.get(mach, ()):
        found = shutil.which(name) or next(iter(sorted(glob.glob(f"/opt/esp/tools/*/*/*/bin/{name}"))), None)
        if found:
            return found
    sys.exit(f"backtrace: no addr2line for ELF machine {mach} on PATH (tried {TOOLS.get(mach, ())}); "
             "source ESP-IDF's export.sh or pass --addr2line")


def decode(tool, elf, addrs):
    out = subprocess.run([tool, "-a", "-f", "-i", "-C", "-e", elf] + [f"0x{a:08x}" for a in addrs],
                         check=True, capture_output=True, text=True).stdout.splitlines()
    lines, i = [], 0
    while i < len(out):
        if out[i].startswith("0x"):
            addr, first, i = out[i], True, i + 1
            while i + 1 < len(out) and not out[i].startswith("0x"):
                loc = out[i + 1].split(" (discriminator")[0]
                lines.append(f"0x{int(addr, 16):08x} {out[i]}:{loc}" if first else f"           inlined into {out[i]}:{loc}")
                first, i = False, i + 2
        else:
            i += 1
    return lines


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("elf")
    ap.add_argument("text", nargs="+", help="addresses, or the up/log `fault:` line")
    ap.add_argument("--addr2line", help="the cross addr2line to use")
    ap.add_argument("--force", action="store_true", help="decode even when the ELF's SHA does not match")
    a = ap.parse_args(argv)
    addrs, sha = parse(" ".join(a.text))
    if not addrs:
        sys.exit("backtrace: no 0x........ addresses in the input")
    if sha:
        with open(a.elf, "rb") as f:
            have = hashlib.sha256(f.read()).hexdigest()
        if not have.startswith(sha.lower()) and not a.force:
            sys.exit(f"backtrace: the fault names ELF {sha}, {a.elf} is {have[:len(sha)]} - "
                     "decode against the image that crashed (--force to decode anyway)")
    print("\n".join(decode(addr2line(machine(a.elf), a.addr2line), a.elf, addrs)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
