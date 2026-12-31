#!/usr/bin/env python3
"""A panel start-up record (HW-288) as the console lines that send it, one after the other's answer, to the probe or the panel.

    python3 tools/lcdinit.py FILE.json

The file: {"controller": name, "tables": [{"steps": [[command, data, pause in ms], ...], "id": hex}, ...]}, command and data in hex; with
several tables "id_register" (hex) and an "id" each. Optional: "even_windows", "reset_active_high", "max_mhz". This repository holds no
table of a real controller: a table comes with the board, from whoever knows its source and licence.
"""
import json
import struct
import sys
import zlib
from pathlib import Path

EVEN_WINDOWS = 0x01
RESET_HIGH = 0x02
LINE_BYTES = 32   # the probe's console takes 95 characters a line


def body(steps):
    """(command, data length, pause) and the data, one step after the other."""
    return b"".join(struct.pack("BBB", int(command, 16), len(data) // 2, pause) + bytes.fromhex(data) for command, data, pause in steps)


def record(entry):
    """The bytes of an entry, as board_io_init_table.h lays them out."""
    name = entry["controller"].encode()
    register = int(entry.get("id_register", "0"), 16)
    ids = [bytes.fromhex(table.get("id", "")) for table in entry["tables"]]
    flags = (EVEN_WINDOWS if entry.get("even_windows") else 0) | (RESET_HIGH if entry.get("reset_active_high") else 0)
    out = struct.pack("BB", flags, len(name)) + name
    out += struct.pack("BBBB", register, len(ids[0]), len(ids), entry.get("max_mhz", 0))
    for ident, table in zip(ids, entry["tables"]):
        steps = body(table["steps"])
        out += ident + struct.pack("<H", len(steps)) + steps
    out = b"LIT1" + struct.pack("<H", len(out) + 10) + out
    return out + struct.pack("<I", zlib.crc32(out))


def lines(blob):
    return [f"lcdinit {at} {len(blob)} {blob[at:at + LINE_BYTES].hex()}" for at in range(0, len(blob), LINE_BYTES)]


if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1].startswith("-"):
        sys.exit(__doc__)
    print("\n".join(lines(record(json.loads(Path(sys.argv[1]).read_text())))))
