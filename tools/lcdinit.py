#!/usr/bin/env python3
"""A panel's start-up tables (HW-288) as the console lines that send them, one after the other's answer, to the probe or the panel.

    python3 tools/lcdinit.py [--panel] FILE.json

--panel packs longer lines, which take less of the panel's settings flash; the probe's console takes only the short ones.

The file: {"controller": name, "tables": [{"steps": [[command, data, pause in ms], ...], "id": hex}, ...]}, command and data in hex; with
several tables "id_register" (hex) and an "id" each. Optional: "even_windows", "reset_active_high", "max_mhz". This repository holds no
table of a real controller: a table comes with the board, from whoever knows its source and licence.
"""
import json
import sys
import zlib
from pathlib import Path

FORMAT = 2
EVEN_WINDOWS = 0x01
RESET_HIGH = 0x02
PAUSE_UNIT_MS = 10
PROBE_BYTES = 40    # a line of the probe's console is at most 95 characters
PANEL_BYTES = 128   # BOARD_IO_PIECE_BYTES


def packed(step, room):
    """One step as components/board_io/include/board_io_steps.h lays it out."""
    command, data, pause = int(step[0], 16), bytes.fromhex(step[1]), step[2]
    if pause % PAUSE_UNIT_MS or not 0 <= pause <= 255 * PAUSE_UNIT_MS:
        raise ValueError(f"command {step[0]}: a pause is 0 to 2550 ms in tens, not {pause}")
    if len(data) + 3 > room:
        raise ValueError(f"command {step[0]}: {len(data)} data bytes do not fit a line of {room}")
    return bytes((command, len(data), pause // PAUSE_UNIT_MS)) + data


def pieces(steps, room):
    """The steps in pieces of at most `room` bytes, none cut in two."""
    out = []
    for step in steps:
        one = packed(step, room)
        if out and len(out[-1]) + len(one) <= room:
            out[-1] += one
        else:
            out.append(one)
    if not out:
        raise ValueError("a table without a step")
    return out


def record(entry, room=PROBE_BYTES):
    """The pieces of an entry: the head as board_io_init_driver.c reads it, then each table's."""
    register = int(entry.get("id_register", "0"), 16)
    tables = [(bytes.fromhex(table.get("id", "")), pieces(table["steps"], room)) for table in entry["tables"]]
    flags = (EVEN_WINDOWS if entry.get("even_windows") else 0) | (RESET_HIGH if entry.get("reset_active_high") else 0)
    head = bytes((FORMAT, flags, entry.get("max_mhz", 0), register, len(tables[0][0]), len(tables)))
    head += b"".join(ident + bytes((len(parts),)) for ident, parts in tables) + entry["controller"].encode()
    if len(head) > room or 1 + sum(len(parts) for _, parts in tables) > 100:
        raise ValueError("the record is too long")
    return [head, *(part for _, parts in tables for part in parts)]


def lines(parts):
    return [f"lcdinit {index} {part.hex()}" for index, part in enumerate(parts)] + [f"lcdinit end {len(parts)} {zlib.crc32(b''.join(parts)):08x}"]


if __name__ == "__main__":
    words = sys.argv[1:]
    room = PANEL_BYTES if words[:1] == ["--panel"] else PROBE_BYTES
    words = words[1:] if room == PANEL_BYTES else words
    if len(words) != 1 or words[0].startswith("-"):
        sys.exit(__doc__)
    print("\n".join(lines(record(json.loads(Path(words[0]).read_text()), room))))
