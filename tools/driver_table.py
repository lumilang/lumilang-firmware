#!/usr/bin/env python3
# @req HW-97
"""What board_io's Kconfig and its driver table say: each switch and what it needs, which switches a firmware leaves on, and the table's rows.
Shared by tools/lcdgolden.py, the board_io tests and tools/hwsupport.py."""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BOARD_IO = ROOT / "components/board_io"
TABLE_SOURCE = BOARD_IO / "board_io_panel.c"
# Switches that gate no display driver row: a bus, the SPI touch parts, the motion sensors, the co-processor links, the shift-register latch,
# the e-paper PMIC, the touch bar, the buzzer, the WS2812 LED, the e-paper greys, the untried expanders, the SSD1683 row's cascade, the DSI glass ID read,
# the mixed ST7701 init bus.
ROWLESS_SWITCHES = {"BOARD_IO_BUS_QSPI", "BOARD_IO_TOUCH_SPI", "BOARD_IO_MOTION_BMI270", "BOARD_IO_MOTION_LSM6DS", "BOARD_IO_MOTION_QMI8658",
                    "BOARD_IO_MOTION_ICM42670", "BOARD_IO_MOTION_KXTJ3", "BOARD_IO_MOTION_BMA530", "BOARD_IO_MOTION",
                    "BOARD_IO_COPROCESSOR_LINK", "BOARD_IO_SHIFT_REGISTER", "BOARD_IO_AT_MODEM", "BOARD_IO_EPD_POWER", "BOARD_IO_TOUCH_BAR",
                    "BOARD_IO_BUZZER", "BOARD_IO_LED_STRIP", "BOARD_IO_EPD_GREY4", "BOARD_IO_EXPANDER_CH32V003", "BOARD_IO_EXPANDER_MCP23017",
                    "BOARD_IO_EXPANDER_M5STACK", "BOARD_IO_EXPANDER_PCAL6416", "BOARD_IO_EXPANDER_STC8H1K28", "BOARD_IO_DRIVER_SSD1683_CASCADE",
                    "BOARD_IO_DSI_PANEL_ID", "BOARD_IO_ST7701_MIXED_BUS", "BOARD_IO_PMIC_PANEL"}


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


EXPERIMENTAL_FRAGMENT = ROOT / "panel" / "sdkconfig.experimental"
SWITCH_ON = re.compile(r"^CONFIG_(BOARD_IO_\w+)=y$", re.M)


def experimental_names():
    """The lower-case part names of every driver only the experimental images carry (components/board_io/experimental_drivers.yml, HW-274)."""
    import yaml
    path = ROOT / "components" / "board_io" / "experimental_drivers.yml"
    rows = yaml.safe_load(path.read_text())["drivers"] if path.is_file() else []
    return {name.lower() for row in rows for name in row["names"]}


def experimental_switches():
    """The switches the experimental images turn on over the panel's own: every image's (panel/sdkconfig.experimental, HW-274), then
    those only some carry."""
    text = EXPERIMENTAL_FRAGMENT.read_text() if EXPERIMENTAL_FRAGMENT.is_file() else ""
    return SWITCH_ON.findall(text) + sorted(switches_of_some_images())


def switches_of_some_images():
    """{switch: the images whose experimental build alone carries it}, from targets.json `experimental_fragments`. @req HW-285"""
    images = {}
    for name, target in json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"].items():
        for fragment in target.get("experimental_fragments", []):
            for switch in SWITCH_ON.findall((ROOT / "panel" / fragment).read_text()):
                images.setdefault(switch, set()).add(name)
    return images


def table_rows():
    """(switch, family, buses, driver) for each row of board_io_panel.c's driver table; a row of dcs_panel.c's tables goes by its family."""
    table = TABLE_SOURCE.read_text().split("DRIVERS[] = {", 1)[1].split("};", 1)[0]
    rows = re.findall(r"#if CONFIG_(\w+)\n\s+\{BOARD_IO_PANEL_(\w+), ([^,]+), create_(\w+)\},\n#endif", table)
    if not rows:
        sys.exit("board_io_panel.c: the DRIVERS table is not where tools/driver_table.py looks")
    return [(switch, family, buses, family.lower() if driver == "from_table" else driver) for switch, family, buses, driver in rows]
