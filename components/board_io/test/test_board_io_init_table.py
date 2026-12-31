#!/usr/bin/env python3
# @req HW-288
"""The panel start-up record on the host: tools/lcdinit.py's lines, fed to board_io_init_table.c and sent by dcs_panel.c, arrive as the
tables that were packed; a record outside a limit or damaged on the way is refused whole. Every table here is made up.

    python3 components/board_io/test/test_board_io_init_table.py
"""
import json
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
sys.path.insert(0, str(COMPONENT.parent.parent / "tools"))
import lcdinit  # noqa: E402


def build(directory, name="init_table", **sources):
    program = Path(directory) / name
    stub = HERE / "epd_stub"
    files = [sources.get(source, COMPONENT / f"{source}.c") for source in ("board_io_init_table", "dcs_panel")]
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover",
                    "-DCONFIG_BOARD_IO_INIT_TABLE=1", f"-I{stub}", f"-I{COMPONENT / 'include'}", f"-iquote{COMPONENT}", "-o", str(program),
                    str(HERE / "test_board_io_init_table.c"), str(stub / "epd_stub.c"), *map(str, files)], check=True)
    return program


def fed(program, lines):
    run = subprocess.run([str(program)], input="".join(f"{line}\n" for line in lines), capture_output=True, text=True)
    return run.stdout if run.returncode == 0 else f"exit {run.returncode}\n{run.stderr}"


def words(blob):
    return [line.split(" ", 1)[1] for line in lcdinit.lines(blob)]


# Made up: no controller starts with these.
LONG = [["A0", "00112233445566778899AABBCCDDEEFF", 0], ["A1", "", 5], ["A2", "7F" * 64, 0]] * 12
SAMPLES = {
    "one table": {"controller": "MADEUP1", "tables": [{"steps": [["01", "", 20], ["C5", "0102", 0], ["11", "", 120], ["29", "", 0]]}]},
    "two told apart by an id": {"controller": "MADEUP2", "id_register": "04", "even_windows": True, "max_mhz": 36, "tables": [
        {"id": "00112233", "steps": [["11", "", 120], ["B1", "0A0B0C", 0]]}, {"id": "00112244", "steps": LONG}]},
    "a reset held high": {"controller": "MADEUP3", "reset_active_high": True, "tables": [{"steps": [["29", "", 10]]}]},
}


def expected(entry):
    """What the console program prints for `entry`: every command in its QSPI frame, each pause, then one window and its pixels."""
    register = int(entry.get("id_register", "0"), 16)
    out = [f"record {entry['controller']} flags={int(bool(entry.get('even_windows'))) | 2 * bool(entry.get('reset_active_high'))} register={register} tables={len(entry['tables'])}"]
    for index, table in enumerate(entry["tables"]):
        out.append(f"table {index} picked={index} without_id={-1 if register else 0}")
        for command, hexes, pause in table["steps"]:
            out.append(" ".join([f"tx 200{command}00", *(hexes[at:at + 2] for at in range(0, len(hexes), 2))]))
            out += [f"wait {pause}"] if pause else []
        out += ["tx 2002A00 00 02 00 03", "tx 2002B00 00 04 00 05", "color 32002C00 bytes=8"]
    out.append(f"unknown_id={-1 if register else 0}")
    return "\n".join(out) + "\n"


def sealed(flags=0, name=b"X", register=0, ids=(b"",), bodies=(b"\x11\x00\x00",), magic=b"LIT1", extra=b""):
    out = struct.pack("BB", flags, len(name)) + name + struct.pack("BBBB", register, len(ids[0]), len(bodies), 0)
    out += b"".join(ident + struct.pack("<H", len(body)) + body for ident, body in zip(ids, bodies)) + extra
    out = magic + struct.pack("<H", len(out) + 10) + out
    return out + struct.pack("<I", zlib.crc32(out))


def step(command=0x11, data=b"", pause=0):
    return struct.pack("BBB", command, len(data), pause) + data


# name, the record, the reason it is refused with
REFUSED = [
    ("magic", sealed(magic=b"LIT2"), "not a start-up record"),
    ("flag", sealed(flags=4), "an unknown flag"),
    ("no name", sealed(name=b""), "no controller name"),
    ("a quote in the name", sealed(name=b'A"B'), "no controller name"),
    ("two tables without an id", sealed(ids=(b"", b""), bodies=(step(), step())), "a bad number of tables"),
    ("a register without id bytes", sealed(register=4), "a bad id register"),
    ("five tables", sealed(register=4, ids=(b"\x01",) * 5, bodies=(step(),) * 5), "a bad number of tables"),
    ("empty table", sealed(bodies=(b"",)), "an empty table"),
    ("half a step", sealed(bodies=(b"\x11\x00",)), "a step runs past its table"),
    ("data past the table", sealed(bodies=(b"\x11\x02\x00\x01",)), "a step runs past its table"),
    ("65 data bytes", sealed(bodies=(step(data=bytes(65)),)), "a command carries too many bytes"),
    ("513 commands", sealed(bodies=(step() * 513,)), "too many commands"),
    ("2040 ms", sealed(bodies=(step(pause=255) * 8,)), "the pauses add up to too long"),
    ("table over 2048 bytes", sealed(bodies=(step(data=bytes(64)) * 31,)), "a table is too long"),
    ("trailing byte", sealed(extra=b"\x00"), "bytes after the last table"),
]
AT_THE_LIMIT = [sealed(bodies=(step() * 512,)), sealed(bodies=(step(data=bytes(64)) * 30,)), sealed(bodies=(step(pause=250) * 8,))]


def check(program):
    faults = []
    for name, entry in SAMPLES.items():
        got = fed(program, words(lcdinit.record(entry)))
        if got != expected(entry):
            faults.append(f"{name}: what went out is not its table: {got[:200]!r}")
    for name, blob, why in REFUSED:
        got = fed(program, words(blob))
        if got != f"refused: {why}\n":
            faults.append(f"{name}: {got[:120]!r}")
    for index, blob in enumerate(AT_THE_LIMIT):
        if not fed(program, words(blob)).startswith("record X"):
            faults.append(f"limit {index}: a record at the limit is refused")
    if any(len(line) > 95 for line in lcdinit.lines(sealed(bodies=(step(data=bytes(64)) * 30,) * 2, ids=(b"\x01", b"\x02"), register=4))):
        faults.append("a line is longer than the probe's console takes")
    good = sealed()
    flipped = good[:-5] + bytes([good[-5] ^ 1]) + good[-4:]
    long = words(sealed(bodies=(step(data=bytes(60)),)))
    lines = [("a flipped bit", words(flipped), "refused: the checksum does not match\n"),
             ("a lost line", long[:1] + long[2:], "refused: a line is missing; send the record again from offset 0\n"),
             ("a cut line", [long[0][:-1]], "refused: the bytes are cut short or too many\n"),
             ("not hex", ["0 12 zz"], "refused: not hex\n"),
             ("too long a record", ["0 4097 00"], "refused: a line is <offset> <total> <hex>, a record at most 4096 bytes\n"),
             ("no numbers", ["hello"], "refused: a line is <offset> <total> <hex>, a record at most 4096 bytes\n"),
             ("a middle line first", long[1:2], "refused: a line is missing; send the record again from offset 0\n"),
             ("clear", ["clear"], "cleared\n")]
    for name, sent, said in lines:
        got = fed(program, sent)
        if got != said:
            faults.append(f"{name}: {got[:160]!r}")
    if not fed(program, long[:1] + long).startswith("record X"):
        faults.append("offset 0 does not start over")
    return faults


# name, source, what is broken
MUTANTS = [
    ("no checksum", "board_io_init_table", "== sum ? NULL", "== sum || 1 ? NULL"),
    ("no pause limit", "board_io_init_table", "return pauses > BOARD_IO_INIT_PAUSES_MS_MAX ?", "return 0 ?"),
    ("no step limit", "board_io_init_table", "if (++table->steps > BOARD_IO_INIT_STEPS_MAX)", "if (++table->steps > 60000)"),
    ("a dropped pause", "board_io_init_table", ".delay_ms = step[2]}", ".delay_ms = 0}"),
    ("no QSPI frame", "dcs_panel", "command = panel->quad ? (int) (0x02u << 24 | (unsigned) command << 8) : command;\n", ""),
    ("pixels on the command opcode", "dcs_panel", "0x32u << 24", "0x02u << 24"),
]


def printed(directory):
    """tools/lcdinit.py on a file prints the lines that send it."""
    entry, file = SAMPLES["two told apart by an id"], Path(directory) / "entry.json"
    file.write_text(json.dumps(entry))
    run = subprocess.run([sys.executable, str(COMPONENT.parent.parent / "tools" / "lcdinit.py"), str(file)], capture_output=True, text=True)
    said = run.returncode == 0 and run.stdout.splitlines() == lcdinit.lines(lcdinit.record(entry))
    return [] if said else [f"lcdinit.py: exit {run.returncode} {run.stdout[:80]!r}{run.stderr[:200]}"]


def run_all():
    with tempfile.TemporaryDirectory() as directory:
        faults = check(build(directory)) + printed(directory)
        for name, source, old, new in MUTANTS:
            text = (COMPONENT / f"{source}.c").read_text()
            if text.count(old) != 1:
                faults.append(f"mutant {name}: its target is not there exactly once")
                continue
            copy = Path(directory) / f"{source}.c"
            copy.write_text(text.replace(old, new))
            if not check(build(directory, "mutant", **{source: copy})):
                faults.append(f"mutant {name} is not caught")
    return faults


if __name__ == "__main__":
    problems = run_all()
    for problem in problems:
        print("FAIL:", problem)
    print(f"board_io init table: {len(problems)} failure(s)")
    sys.exit(1 if problems else 0)
