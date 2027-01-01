#!/usr/bin/env python3
# @req HW-288
"""A panel's start-up table on the host: tools/lcdinit.py's lines, taken by board_io_init_driver.c into a fake settings flash and sent by
dcs_panel.c, reach the wire byte for byte with their pauses. A transfer that is damaged, breaks off, loses power at any write or finds the
flash full leaves the old table in use. Every table here is made up.

    python3 components/board_io/test/test_board_io_init_driver.py
"""
import json
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
sys.path.insert(0, str(COMPONENT.parent.parent / "tools"))
import lcdinit  # noqa: E402

POWER_ON, RESTART, PANIC, TASK_WATCHDOG, BROWNOUT = 1, 2, 3, 5, 7
WINDOW = ["tx 2002A00 00 02 00 03", "tx 2002B00 00 04 00 05", "color 32002C00 bytes=8"]
SUM, FULL = "error 109", "error 1105"   # ESP_ERR_INVALID_CRC, ESP_ERR_NVS_NOT_ENOUGH_SPACE

# Made up: no controller starts with these.
LONG = [["A0", "00112233445566778899AABBCCDDEEFF", 0], ["A1", "", 10], ["A2", "7F" * 32, 0], ["A3", "5A", 2550]] * 12
OLD = {"controller": "MADEUP", "tables": [{"steps": [["01", "", 20], ["C5", "0102", 0], ["11", "", 120], ["29", "", 0]]}]}
NEW = {"controller": "MADEUP", "id_register": "04", "even_windows": True, "max_mhz": 36, "tables": [
    {"id": "00112233", "steps": [["11", "", 120], ["B1", "0A0B0C", 0]]}, {"id": "00112244", "steps": LONG}]}
RESET_HIGH = {"controller": "MADEUP", "reset_active_high": True, "tables": [{"steps": [["29", "", 10]]}]}


def build(directory, name="driver", **sources):
    program, stub = Path(directory) / name, HERE / "epd_stub"
    files = [sources.get(source, COMPONENT / f"{source}.c") for source in ("board_io_init_driver", "dcs_panel")]
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover",
                    "-DCONFIG_BOARD_IO_INIT_TABLE=1", f"-I{HERE / 'init_stub'}", f"-I{stub}", f"-I{COMPONENT / 'include'}", f"-iquote{COMPONENT}",
                    "-o", str(program), str(HERE / "test_board_io_init_driver.c"), str(stub / "epd_stub.c"), *map(str, files)], check=True)
    return program


def ran(program, *lines):
    run = subprocess.run([str(program)], input="".join(f"{line}\n" for line in lines), capture_output=True, text=True)
    return run.stdout.splitlines() if run.returncode == 0 else [f"exit {run.returncode}", run.stderr[-600:]]


def says(entry, room=lcdinit.PROBE_BYTES):
    return ["say " + line.split(" ", 1)[1] for line in lcdinit.lines(lcdinit.record(entry, room))]


def wire(entry, index=0):
    """What bringing `entry`'s table `index` up prints: the id read, the reset, every command in its QSPI frame, each pause, one window."""
    active = int(bool(entry.get("reset_active_high")))
    reset = [f"gpio 5={active}", "wait 20", f"gpio 5={1 - active}", "wait 120"]
    out = [*reset, "id read at 3000000 Hz", "rx B000400 4"] if entry.get("id_register") else []
    out = [line.replace("rx B", "rx 0B") for line in out] + reset
    waited = 0
    for command, hexes, pause in entry["tables"][index]["steps"]:
        out += [f"wait {waited}"] if waited else []
        out.append(" ".join([f"tx 200{command}00", *(hexes[at:at + 2] for at in range(0, len(hexes), 2))]))
        waited = pause
    return out + ([f"wait {waited}"] if waited else []) + WINDOW + [f"up, windows {'even' if entry.get('even_windows') else 'any'}"]


def check_wire(program):
    faults = []
    for room in (lcdinit.PROBE_BYTES, lcdinit.PANEL_BYTES):
        for name, entry, ident, index in (("one table", OLD, "0", 0), ("the first of two by id", NEW, "00112233", 0),
                                          ("the second", NEW, "00112244", 1), ("a reset held high", RESET_HIGH, "0", 0)):
            sent = says(entry, room)
            got = ran(program, *sent, "start 1", f"open madeup {ident}")
            if got != ["ok"] * len(sent) + wire(entry, index):
                faults.append(f"{name}, {room} bytes a line: what went out is not its table: {got[len(sent):][:12]}")
    got = ran(program, *says(NEW), "open MADEUP 00112255", "open MADEUP -", "open OTHER 0", "clock MADEUP 40000000", "clock MADEUP 10000000", "clock OTHER 40000000")
    got = [line for line in got if line != "ok" and not line.startswith(("gpio", "wait", "rx", "id read"))]
    if got != ["not driven", "not driven", "no table", "36000000", "10000000", "40000000"]:
        faults.append(f"an unknown id, an unread one, another controller, the clock: {got}")
    return faults


def in_use(program, *lines):
    """Which record a start after `lines` brings up: "old", "new", "none", or what else came out; and the items the flash holds."""
    return shown_by(ran(program, *lines, "start 1", "items", "open MADEUP 00112244"))


def shown_by(got):
    while got and not got[0].endswith(" items"):
        got.pop(0)
    shown = {"old": wire(OLD), "new": wire(NEW, 1), "none": ["no table"]}
    return next((name for name, want in shown.items() if got[1:] == want), str(got[:6])), got[0] if got else ""


def check_cut(program):
    """The power goes before every single write of a transfer over an old table, of the first transfer, and of clear."""
    faults = []
    old, new = says(OLD), says(NEW)
    kept, whole = in_use(program, *old)[1], in_use(program, *new)[1]
    for case, before, during, allowed in (("over an old table", old, new, {"old": kept, "new": whole}), ("the first", [], new, {"none": "0 items", "new": whole}),
                                          ("clear", old, ["say clear"], {"old": kept, "none": "0 items"}),
                                          ("clear, the second slot in use", [*new, *old], ["say clear"], {"old": kept, "none": "0 items"})):
        results = []
        for write in range(200):
            lines = [*before, f"cut {write}", *during]
            got = ran(program, *lines, "start 1", "items", "open MADEUP 00112244")
            state, items = shown_by(list(got))
            if allowed.get(state) != items:
                faults.append(f"{case}, power gone before write {write}: {state} in use, {items}")
            results.append(state)
            if "power gone" not in got:
                break
        if len(set(results)) != 2 or results != sorted(results, key=results.index):
            faults.append(f"{case}: the states are {results}, expected one change")
        if write < 2:
            faults.append(f"{case}: only {write} writes were cut")
    return faults


def check_kept(program):
    """What may go wrong on the way, with an old table in use."""
    old, new = says(OLD), says(NEW)
    changed = [new[0], new[1][:-1] + ("0" if new[1][-1] != "0" else "1"), *new[2:]]
    kept = in_use(program, *old)
    faults = []
    for name, sent, last in (("a changed digit", changed, SUM), ("a lost line", [new[0], *new[2:]], SUM), ("two lines swapped in number", [new[0], new[2], *new[2:]], SUM),
                             ("breaks off", new[:-1], "ok"), ("a second sum", [*new[:-1], new[-1][:-1] + ("0" if new[-1][-1] != "0" else "1")], SUM),
                             ("no end line but an early one", [new[0], "say end 1 0"], SUM), ("an end with nothing sent", ["say end 4 0"], SUM)):
        got = ran(program, *old, *sent)
        if got[-1] != last or in_use(program, *old, *sent) != kept:
            faults.append(f"{name}: {got[-1]}, then {in_use(program, *old, *sent)}")
    for bad in ("say", "say 0", "say 0 ", "say 0 zz", "say 0 123", "say 0 " + "00" * 129, "say 100 00", "say -1 00", "say end", "say end 1", "say hello"):
        if ran(program, *old, bad)[-1] != "error 102" or in_use(program, *old, bad) != kept:
            faults.append(f"{bad!r}: {ran(program, *old, bad)[-1]}")
    if in_use(program, *new[:3], *new)[0] != "new" or in_use(program, *old, *new, *old) != kept:
        faults.append("piece 0 does not start over, or a third record is not taken")
    return faults


def check_full(program):
    """The settings flash fills up after any piece, or has no room for the mark: the old table stays, the new one leaves nothing behind."""
    old, new, faults = says(OLD), says(NEW), []
    kept = in_use(program, *old)
    items, needed = int(kept[1].split()[0]), len(new) - 1
    for room in range(items, items + needed):
        got = ran(program, *old, f"room {room}", *new)
        if FULL not in got or in_use(program, *old, f"room {room}", *new) != kept:
            faults.append(f"flash full after {room - items} pieces: {in_use(program, *old, f'room {room}', *new)}")
    if in_use(program, *old, f"room {items + needed}", *new)[0] != "new":
        faults.append("a flash with just enough room does not take the new table")
    first = ran(program, f"room {needed}", *new)   # no room for the mark
    if first[-1] != FULL or in_use(program, f"room {needed}", *new) != ("none", "0 items"):
        faults.append(f"no room for the mark: {first[-1]}, {in_use(program, f'room {needed}', *new)}")
    return faults


def check_records(program):
    """Records of the wrong shape under a right sum: refused, never read past."""
    def sealed(*pieces):
        return [f"say {index} {piece.hex()}" for index, piece in enumerate(pieces)] + [f"say end {len(pieces)} {zlib.crc32(b''.join(pieces)):x}"]
    step = bytes((0x11, 0, 0))
    shapes = (("another format", (bytes((1, 0, 0, 0, 0, 1, 1)) + b"X", step)), ("no name", (bytes((2, 0, 0, 0, 0, 1, 1)), step)),
              ("a long name", (bytes((2, 0, 0, 0, 0, 1, 1)) + b"X" * 24, step)), ("no table", (bytes((2, 0, 0, 0, 0, 0)) + b"XX", step)),
              ("five tables", (bytes((2, 0, 0, 4, 1, 5)) + bytes((1, 1)) * 5 + b"X", *[step] * 5)), ("two tables without an id", (bytes((2, 0, 0, 0, 0, 2, 1, 1)) + b"X", step, step)),
              ("an id without a register", (bytes((2, 0, 0, 0, 1, 1, 1, 1)) + b"X", step)), ("a register without an id", (bytes((2, 0, 0, 4, 0, 1, 1)) + b"X", step)),
              ("five id bytes", (bytes((2, 0, 0, 4, 5, 1)) + bytes(5) + bytes((1,)) + b"X", step)), ("rows past the head", (bytes((2, 0, 0, 4, 4, 4, 1)), step)),
              ("a piece too many", (bytes((2, 0, 0, 0, 0, 1, 1)) + b"X", step, step)), ("a piece too few", (bytes((2, 0, 0, 0, 0, 1, 2)) + b"X", step)),
              ("half a step", (bytes((2, 0, 0, 0, 0, 1, 1)) + b"X", step + b"\x11\x00")), ("data past the piece", (bytes((2, 0, 0, 0, 0, 1, 1)) + b"X", b"\x11\x02\x00\x01")),
              ("only a head", (bytes((2, 0, 0, 0, 0, 1, 0)) + b"X",)))
    faults = [f"{name}: {ran(program, *sealed(*pieces))[-1]}" for name, pieces in shapes if ran(program, *sealed(*pieces))[-1] != SUM]
    good = ran(program, *sealed(bytes((2, 0, 0, 0, 0, 1, 1)) + b"X", step))
    return faults if good == ["ok"] * 3 else [*faults, f"the shape these are made from is refused: {good}"]


def check_crash(program):
    """A start right after a crash goes without the table once; a crash a minute later does not count against it."""
    lines, want = says(OLD), []
    for reason, wait, up in ((POWER_ON, 0, True), (PANIC, 0, False), (RESTART, 61000, True), (PANIC, 61000, True), (TASK_WATCHDOG, 0, True),
                             (TASK_WATCHDOG, 0, False), (RESTART, 0, True), (BROWNOUT, 0, False), (POWER_ON, 0, True)):
        lines += [f"start {reason}", "clock MADEUP 5", "open MADEUP 0", *([f"later {wait}"] if wait else [])]
        want += ["5", *(wire(OLD) if up else ["no table"])]
    got = ran(program, *lines)[len(says(OLD)):]
    return [] if got == want else [f"after crashes: {[line for line in got if line.startswith(('up', 'no'))]}"]


def check(program):
    return check_wire(program) + check_cut(program) + check_kept(program) + check_full(program) + check_records(program) + check_crash(program)


# name, the check that sees it, source, what is broken
MUTANTS = [
    ("the slot switched before it is checked", check_kept, "board_io_init_driver", "slot_good(spare, (int) count,", "kept(nvs_set_u8(store(), KEY, (uint8_t) spare)) == ESP_OK && slot_good(spare, (int) count,"),
    ("written over the record in use", check_cut, "board_io_init_driver", "return slot_in_use() == 0 ? 1 : 0;", "return 0;"),
    ("the pieces erased before the mark", check_cut, "board_io_init_driver", "    nvs_erase_key(store(), KEY);   /* first: a table half erased is never in use */\n", ""),
    ("no checksum", check_kept, "board_io_init_driver", " && got == sum;", " && (got == sum || count);"),
    ("steps not checked", check_records, "board_io_init_driver", "    return at == size;", "    return true;"),
    ("a broken-off transfer left lying", check_kept, "board_io_init_driver", "        if (other != slot) {\n            empty(other);", "        if (0) {\n            empty(other);"),
    ("only one slot emptied where none is in use", check_cut, "board_io_init_driver", "        if (other != slot) {", "        if (other == (slot == 0)) {"),
    ("no second chance after a crash", check_crash, "board_io_init_driver", "s_skipped = crashed_on_it();", "s_skipped = crashed_on_it() && false;"),
    ("a dropped pause", check_wire, "dcs_panel", "        pause_ms(step.pause_ms);\n", ""),
    ("no QSPI frame", check_wire, "dcs_panel", "command = panel->quad ? (int) (0x02u << 24 | (unsigned) command << 8) : command;\n", ""),
    ("pixels on the command opcode", check_wire, "dcs_panel", "0x32u << 24", "0x02u << 24"),
]


def check_tool(directory):
    """tools/lcdinit.py on a file prints the lines that send it, for either console, and refuses what a record cannot hold."""
    faults, file, tool = [], Path(directory) / "entry.json", str(COMPONENT.parent.parent / "tools" / "lcdinit.py")
    for entry, words, room in ((NEW, [], lcdinit.PROBE_BYTES), (NEW, ["--panel"], lcdinit.PANEL_BYTES)):
        file.write_text(json.dumps(entry))
        run = subprocess.run([sys.executable, tool, *words, str(file)], capture_output=True, text=True)
        if run.returncode or run.stdout.splitlines() != lcdinit.lines(lcdinit.record(entry, room)):
            faults.append(f"lcdinit.py: exit {run.returncode} {run.stdout[:80]!r}{run.stderr[:200]}")
    if any(len(line) > 95 for line in lcdinit.lines(lcdinit.record(NEW))):
        faults.append("a line is longer than the probe's console takes")
    for name, steps in (("a pause of 15 ms", [["11", "", 15]]), ("a pause of 2560 ms", [["11", "", 2560]]), ("a command longer than a line", [["11", "00" * 40, 0]]), ("no step", [])):
        try:
            lcdinit.record({"controller": "X", "tables": [{"steps": steps}]})
            faults.append(f"lcdinit.py takes {name}")
        except ValueError:
            pass
    return faults


def run_all():
    with tempfile.TemporaryDirectory() as directory:
        faults = check(build(directory)) + check_tool(directory)
        for name, seen_by, source, old, new in MUTANTS:
            text = (COMPONENT / f"{source}.c").read_text()
            if text.count(old) != 1:
                faults.append(f"mutant {name}: its target is not there exactly once")
                continue
            copy = Path(directory) / f"{source}.c"
            copy.write_text(text.replace(old, new))
            if not seen_by(build(directory, "mutant", **{source: copy})):
                faults.append(f"mutant {name} is not caught")
    return faults


if __name__ == "__main__":
    problems = run_all()
    for problem in problems:
        print("FAIL:", problem)
    print(f"board_io init driver: {len(problems)} failure(s)")
    sys.exit(1 if problems else 0)
