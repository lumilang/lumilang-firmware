#!/usr/bin/env python3
# @req HW-97
"""What board_io's Kconfig and its driver table say: each switch and what it needs, which switches a firmware leaves on, and the table's rows.
Shared by tools/lcdgolden.py, the board_io tests and tools/hwsupport.py."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BOARD_IO = ROOT / "components/board_io"
TABLE_SOURCE = BOARD_IO / "board_io_panel.c"
# Switches that gate no display driver row: a bus, the SPI touch parts, the motion sensors, the co-processor links, the shift-register latch,
# the e-paper PMIC, the touch bar, the buzzer, the mixed ST7701 init bus.
ROWLESS_SWITCHES = {"BOARD_IO_BUS_QSPI", "BOARD_IO_TOUCH_SPI", "BOARD_IO_MOTION_BMI270", "BOARD_IO_MOTION_LSM6DS", "BOARD_IO_MOTION",
                    "BOARD_IO_COPROCESSOR_LINK", "BOARD_IO_SHIFT_REGISTER", "BOARD_IO_AT_MODEM", "BOARD_IO_EPD_POWER", "BOARD_IO_TOUCH_BAR",
                    "BOARD_IO_BUZZER", "BOARD_IO_ST7701_MIXED_BUS"}


def kconfig_switches():
    """{switch: the switches it depends on} for each option of board_io's Kconfig."""
    switches, current = {}, None
    for line in (BOARD_IO / "Kconfig").read_text().splitlines():
        words = line.split()
        if words[:1] == ["config"]:
            current = words[1]
            switches[current] = []
        elif words[:2] == ["depends", "on"] and current:
            switches[current].append(words[2])
    return switches


def switches_on(firmware):
    """The switches FIRMWARE/sdkconfig.defaults leaves on (Kconfig defaults every one to y)."""
    defaults = (ROOT / firmware / "sdkconfig.defaults").read_text()
    off = {match.group(1) or match.group(2) for match in
           re.finditer(r"^# CONFIG_(BOARD_IO_\w+) is not set$|^CONFIG_(BOARD_IO_\w+)=n$", defaults, re.M)}
    return [switch for switch, needs in kconfig_switches().items() if switch not in off and not off & set(needs)]


def table_rows():
    """(switch, family, buses, driver) for each row of board_io_panel.c's driver table."""
    table = TABLE_SOURCE.read_text().split("DRIVERS[] = {", 1)[1].split("};", 1)[0]
    rows = re.findall(r"#if CONFIG_(\w+)\n\s+\{BOARD_IO_PANEL_(\w+), ([^,]+), create_(\w+)\},\n#endif", table)
    if not rows:
        sys.exit("board_io_panel.c: the DRIVERS table is not where tools/driver_table.py looks")
    return rows
