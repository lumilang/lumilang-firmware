#!/usr/bin/env python3
"""A board's panel start-up record (HW-288) from components/board_io/lcd_init_tables.json, as the console lines that send it.

    python3 tools/lcdinit.py --list            the boards with a record
    python3 tools/lcdinit.py BOARD             the `lcdinit` lines, to the probe or the panel, one after the other's answer
"""
import argparse
import json
import struct
import sys
import zlib
from pathlib import Path

TABLES = Path(__file__).resolve().parent.parent / "components" / "board_io" / "lcd_init_tables.json"
EVEN_WINDOWS = 0x01
RESET_HIGH = 0x02
LINE_BYTES = 32   # the probe's console takes 95 characters a line


def load():
    return json.loads(TABLES.read_text())


def body(steps):
    """(command, data length, pause) and the data, one step after the other."""
    return b"".join(struct.pack("BBB", int(command, 16), len(data) // 2, pause) + bytes.fromhex(data) for command, data, pause in steps)


def record(data, board):
    """The board's record, as board_io_init_table.h lays it out."""
    entry = data["records"][board]
    name = entry["controller"].encode()
    register = int(entry.get("id_register", "0"), 16)
    ids = [bytes.fromhex(each.get("id", "")) for each in entry["tables"]]
    flags = (EVEN_WINDOWS if entry.get("even_windows") else 0) | (RESET_HIGH if entry.get("reset_active_high") else 0)
    out = struct.pack("BB", flags, len(name)) + name
    out += struct.pack("BBBB", register, len(ids[0]), len(ids), entry.get("max_mhz", 0))
    for ident, each in zip(ids, entry["tables"]):
        steps = body(data["tables"][each["table"]]["steps"])
        out += ident + struct.pack("<H", len(steps)) + steps
    out = b"LIT1" + struct.pack("<H", len(out) + 10) + out
    return out + struct.pack("<I", zlib.crc32(out))


def lines(blob):
    return [f"lcdinit {at} {len(blob)} {blob[at:at + LINE_BYTES].hex()}" for at in range(0, len(blob), LINE_BYTES)]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("board", nargs="?")
    parser.add_argument("--list", action="store_true")
    args = parser.parse_args()
    data = load()
    if args.list or not args.board:
        print("\n".join(f"{board}  {entry['controller']}" for board, entry in data["records"].items()))
        return 0
    if args.board not in data["records"]:
        sys.exit(f"no record for {args.board}; --list names them")
    print("\n".join(lines(record(data, args.board))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
