#!/usr/bin/env python3
# @req HW-288
"""board_io_init_driver.c on the host: a stored record that cannot drive its panel is refused and never fatal, a start right after a
crash goes without it, and its reset polarity and clock cap reach the pins and the bus.

    python3 components/board_io/test/test_board_io_init_driver.py
"""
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

SAID = """power on: 1
panic at once: 0
restart after that: 1
panic after a minute: 1
watchdog late, then early: 1 0
clock: 20000000 10000000 40000000
identify reset levels: 10
id not read: 0x106
reset levels: 10
after clear: 0
"""


def words(ids, register):
    data = {"records": {"b": {"controller": "ST77916", "reset_active_high": True, "max_mhz": 20,
                              "tables": [{"id": ident, "table": "t"} for ident in ids]}},
            "tables": {"t": {"steps": [["11", "", 1]]}}}
    if register:
        data["records"]["b"]["id_register"] = "04"
    return "".join(line.split(" ", 1)[1] + "\n" for line in lcdinit.lines(lcdinit.record(data, "b")))


def run_all():
    with tempfile.TemporaryDirectory() as directory:
        program, stub = Path(directory) / "driver", HERE / "epd_stub"
        files = [COMPONENT / f"{name}.c" for name in ("board_io_init_driver", "board_io_init_table", "dcs_panel")]
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover",
                        "-DCONFIG_BOARD_IO_INIT_TABLE=1", f"-I{HERE / 'init_stub'}", f"-I{stub}", f"-I{COMPONENT / 'include'}",
                        f"-iquote{COMPONENT}", "-o", str(program), str(HERE / "test_board_io_init_driver.c"), str(stub / "epd_stub.c"),
                        *map(str, files)], check=True)
        records = [Path(directory) / "two", Path(directory) / "one"]
        records[0].write_text(words(("007f7f7f", "00027f7f"), True))
        records[1].write_text(words(("",), False))
        run = subprocess.run([str(program), *map(str, records)], capture_output=True, text=True)
    return [] if run.returncode == 0 and run.stdout == SAID else [f"board_io init driver: exit {run.returncode}\n{run.stdout}{run.stderr}"]


if __name__ == "__main__":
    problems = run_all()
    for problem in problems:
        print("FAIL:", problem)
    print(f"board_io init driver: {len(problems)} failure(s)")
    sys.exit(1 if problems else 0)
