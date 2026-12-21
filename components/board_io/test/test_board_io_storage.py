#!/usr/bin/env python3
# @req HW-220
"""board_io's SD card wiring on the host: the `sd...=` grammar, the rows against the reference catalogue, and no shipped image with the driver.

    python3 components/board_io/test/test_board_io_storage.py

test_board_io_storage.c runs the grammar (board_io_keys.c walks the words), the id lookup and the SDMMC slot pick under ASan and UBSan. Each row of board_io_storage_line.c is
held to its reference entry (boards/reference/boards/<id>.yaml): `sd:` as a line (`sck,cmd,d0[,d1,d2,d3]` is SDMMC, `sck,mosi,miso[,cs]`
is SPI), `supply: ldo<N>` as sdldo=, and a missing SPI cs as the expander's `sd_cs` role. No panel, probe or loader sdkconfig turns
CONFIG_BOARD_IO_STORAGE on. Mutants: each slip put into a copy of the source must turn a check red. Host tier: nothing here ran on a card.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
ROOT = COMPONENT.parent.parent
REFERENCE = ROOT / "boards/reference/boards"
SOURCE = COMPONENT / "board_io_storage_line.c"
KEYS = COMPONENT / "board_io_keys.c"
FLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
ROW = re.compile(r'\{"([a-z0-9_]+)", (?:SDMMC_ONE_LINE|SDMMC_FOUR_LINES|SPI)\(')
MUTANTS = [
    ("only the first row is looked up", "board_io_id_row(BOARDS, sizeof BOARDS / sizeof BOARDS[0],", "board_io_id_row(BOARDS, 1,"),
    ("a 4-bit row loses its LDO", '{"jc1060p470", SDMMC_FOUR_LINES(43, 44, 39, 40, 41, 42, 4)}', '{"jc1060p470", SDMMC_FOUR_LINES(43, 44, 39, 40, 41, 42, 0)}'),
    ("SPI pins swap", '{"wt32_sc01_plus", SPI(39, 40, 38, 41, 0, 0, 0)}', '{"wt32_sc01_plus", SPI(39, 38, 40, 41, 0, 0, 0)}'),
    ("the card is selected high", '{"esp32_s3touchlcd7", SPI(12, 11, 13, -1, 0x24, 4, 0)}', '{"esp32_s3touchlcd7", SPI(12, 11, 13, -1, 0x24, 4, 1)}'),
    ("a GPIO named twice is taken", 'return "a GPIO is named twice";', "continue;"),
    ("sdcs= is taken beside a CS pin", "if (seen[KEY_SELECT] != (wiring->bus == BOARD_IO_STORAGE_SPI && wiring->pins[3] < 0)) {",
     "if (!seen[KEY_SELECT] && wiring->bus == BOARD_IO_STORAGE_SPI && wiring->pins[3] < 0) {"),
    ("both buses are taken", "if (seen[KEY_SDMMC] == seen[KEY_SPI]) {", "if (!seen[KEY_SDMMC] && !seen[KEY_SPI]) {"),
    ("a fixed slot is not preferred", "if (same) {\n            return slot;", "if (same && 0) {\n            return slot;"),
    ("the lowest routed slot is taken", "routed = fixed[slot][0] < 0 ? slot : routed;", "routed = fixed[slot][0] < 0 && routed < 0 ? slot : routed;"),
    ("-1 is taken for any pin", "item == unwired;", "1;"),
    ("a repeated key is taken", "if (seen[known]) {", "if (0) {"),
    ("an unknown key is skipped", 'return board_io_keys_reject(reason, reason_size, key, "unknown key");', "return 0;"),
]


def run(command):
    return subprocess.run(command, capture_output=True, text=True)


def build(work, sources=(SOURCE, KEYS), name="test_board_io_storage"):
    program = Path(work) / name
    built = run(["cc", *FLAGS, f"-I{COMPONENT / 'include'}", "-o", str(program), str(HERE / "test_board_io_storage.c"), *map(str, sources),
                 str(COMPONENT / "board_io_power.c")])
    return (program, "") if not built.returncode else (None, built.stderr)


def expander_select(entry):
    """`sdcs=0xAA:PIN:LEVEL` from the expander whose roles name `sd_cs`, its address from the bus device of that chip; None without one."""
    for expander in entry.get("expanders") or []:
        role = (expander.get("roles") or {}).get("sd_cs")
        if role is None:
            continue
        addresses = [device["addr"] for bus in entry.get("i2c") or [] for device in bus.get("devices") or [] if device.get("chip") == expander["chip"]]
        address = expander.get("addr") or (addresses[0] if addresses else None)
        if address is None:
            return None
        return f"sdcs=0x{int(str(address), 16):02x}:{role['pin']}:{int(role.get('active', 'low') == 'high')}"
    return None


def reference_line(entry):
    """The `sd...=` line an entry's facts make, or None where they make none."""
    card = entry.get("sd") or {}
    if all(key in card for key in ("sck", "cmd", "d0")):
        data = [card.get(key) for key in ("d1", "d2", "d3")]
        pins = [card["sck"], card["cmd"], card["d0"], *(data if all(pin is not None for pin in data) else [])]
        supply = str(card.get("supply", ""))
        return " ".join([f"sdmmc={','.join(map(str, pins))}", *([f"sdldo={supply[3:]}"] if supply.startswith("ldo") else [])])
    if all(key in card for key in ("sck", "mosi", "miso")):
        select = None if "cs" in card else expander_select(entry)
        if "cs" not in card and not select:
            return None
        return " ".join([f"sdspi={card['sck']},{card['mosi']},{card['miso']},{card.get('cs', -1)}", *([select] if select else [])])
    return None


def check_rows(program):
    """Every row equals its reference entry's line; a row with no entry, or an entry the line cannot be made from, fails."""
    found = []
    for board in ROW.findall(SOURCE.read_text()):
        path = REFERENCE / f"{board}.yaml"
        if not path.exists():
            found.append(f"{board}: a row with no reference entry")
            continue
        line = reference_line(yaml.safe_load(path.read_text()))
        if not line:
            found.append(f"{board}: its reference entry makes no sd line")
            continue
        compared = run([str(program), "row-equals-line", board, line])
        if compared.returncode:
            found.append(f"{board}: {compared.stdout.strip()} ({line})")
    return found


def check_images():
    """No image the project ships turns the driver on; only storage_bench does."""
    shipped = [path for directory in ("panel", "probe", "loader") for path in (ROOT / directory).glob("sdkconfig*")]
    return [f"{path.relative_to(ROOT)} turns CONFIG_BOARD_IO_STORAGE on" for path in shipped if re.search(r"^CONFIG_BOARD_IO_STORAGE=y", path.read_text(), re.M)]


def findings(work, sources=(SOURCE, KEYS), name="test_board_io_storage"):
    program, errors = build(work, sources, name)
    if not program:
        return [f"does not build: {errors.strip()[:600]}"]
    ran = run([str(program)])
    found = [] if ran.returncode == 0 else [f"test_board_io_storage.c: {(ran.stdout + ran.stderr).strip()[:600]}"]
    return found + check_rows(program)


def check_mutants(work):
    found = []
    for what, old, new in MUTANTS:
        original = next((path for path in (SOURCE, KEYS) if old in path.read_text()), None)
        if not original or original.read_text().count(old) != 1:
            found.append(f"mutant '{what}': its text is not in a source once")
            continue
        copy = Path(work) / original.name
        copy.write_text(original.read_text().replace(old, new))
        if not findings(work, tuple(copy if path == original else path for path in (SOURCE, KEYS)), "mutant"):
            found.append(f"mutant not caught: {what}")
    return found


def run_all():
    with tempfile.TemporaryDirectory() as work:
        return findings(work) + check_images() + check_mutants(work)


def main():
    found = run_all()
    for finding in found:
        print("FAIL:", finding)
    print(f"board_io storage: {len(found)} failure(s), {len(ROW.findall(SOURCE.read_text()))} rows, {len(MUTANTS)} mutants")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
