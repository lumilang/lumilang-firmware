#!/usr/bin/env python3
# @req HW-64 @req HW-97 @req HW-182 @req HW-215 @req HW-273
"""board_io's controller table, run on the host over every board file and the reference corpus.

    python3 components/board_io/test/test_board_io.py

Compiles board_io_select.c with a small driver and asks it what each board's
controller and touch controller name. Boards with a file in boards/ are held to the family
their driver is (a rename that moves one fails here); every corpus entry is
classified so the counts are printed, and the chip id table is checked
against the buffer the probe reads it into. HW-65: with the rows of
board_io_panel.c's driver table the panel's switches leave on, no SPI/i80 corpus entry is
refused, ST7789 and ST7796 get their own driver, and a name nobody uses is
refused. HW-67/87/88/89: the M5Stack Tab5's and the Smart 86 Box's files as NVS and setup line, the
PI4IOE5V6408 identity, the Tab5 revision table and the vendor init tables against digests. HW-97: each driver table
row against its Kconfig switch, an object built with a switch off referencing none of that driver, and epd_panel.c's trace on fakes against golden/epd.trace.
HW-182: the DSI frame gate on a scripted scan-out, with a mutant per rule. HW-215: the co-processor link's COBS codec, with a
mutant per rule. HW-273: the esp-at modem's command lines and answer parsing, with a mutant per rule. HW-40: the SPI touch's own bus, with a
mutant per rule. HW-220: test_board_io_storage.py's checks. Exits 1 on a failure.
"""
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import lcdgolden  # noqa: E402
import test_board_io_line  # noqa: E402
import test_board_io_storage  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))
from classifier import build, choose, classify  # noqa: E402,F401

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
ROOT = COMPONENT.parent.parent

# What each listed board's file names (boards/*.yml), and the family its driver is.
LISTED_PANEL = {
    "dis03024h": "ili9341", "dis08070h": "unknown", "dlc35010r": "ili9488",
    "esp32-2424s012": "gc9a01", "esp32-4848s040c": "st7701", "m5dial": "gc9a01",
    "nm-epd-420": "ssd1683", "trmnl-og-75": "uc8179", "waveshare-p4-7b": "ek79007",
    "m5stack-tab5": "st7123", "waveshare-esp32-s3-smart-86-box": "st7701",
}
LISTED_TOUCH = {
    "dis03024h": "XPT2046", "dis08070h": "GT911", "dlc35010r": "FT5x06", "esp32-2424s012": "CST816",
    "esp32-4848s040c": "GT911", "m5dial": "FT5x06", "waveshare-p4-7b": "GT911",
    "m5stack-tab5": "ST7123", "waveshare-esp32-s3-smart-86-box": "GT911",
}
# The spellings the corpus and vendors use, against the family.
SPELLINGS = {
    "ST7789V": "st7789", "st7789v3": "st7789", "ILI9341V": "ili9341", "ILI9342C": "ili9341",
    "GC9A01A": "gc9a01", "gc9a01": "gc9a01", "ST7796S": "st7796", "ST7701S": "st7701",
    "ST7789 / ILI9341 runtime auto-detected": "st7789", "SSD1683:bwy": "ssd1683",
    "": "unknown", "ST7735": "st7735", "ST7735S": "st7735", "GC9107": "gc9107", "JD9365": "jd9365", "ST7123": "st7123",
    "AXS15231B": "axs15231b", "SH8601Z": "sh8601", "CO5300": "co5300", "JD79676": "jd79676",
    "ED2208 / UC8179C": "epd_colour", "SPD1656 / UC8159": "epd_colour", "SPD1656": "epd_colour", "T133A01": "epd_colour",
    "SSD1656": "unknown",   # a tri-colour Solomon part, not the colour SPD1656
}
# Touch spellings the corpus uses (HW-66); GSL3680 stays unknown, its only driver being GPL-only.
TOUCH_SPELLINGS = {"CST328": "CST328", "AXS15231": "AXS15231B", "AXS15231B": "AXS15231B", "CHSC6540": "CHSC6x",
                   "CHSC6X": "CHSC6x", "GSL3680": "unknown", "FT6336U": "FT5x06", "CST816T": "CST816",
                   "TT21100": "TT21100", "GT1151": "GT1151", "STMPE610": "STMPE610", "GT9271": "GT911",
                   "TT21100 / GT911 (runtime auto-detected via I2C probe)": "GT911"}

# No driver and no init to borrow: the panel refuses it and experimental_boards.py leaves the board out, so the corpus may hold it.
UNDRIVEN = ("GC9309", "JD9853", "JD9855", "ST7305", "SH1107")   # JD9853: no driver yet (display-fleet#2146); ST7305: a reflective LCD; SH1107: an I2C OLED (display-fleet#2148)

# What the panel image does with names a board might give (HW-65).
CHOICES = {"XYZ9999": ("refused", "unknown"), "ST7789V": ("own", "st7789"), "ST7796S": ("own", "st7796"),
           "ILI9342C": ("own", "ili9341"), "": ("fallthrough", "ili9341"),
           "['ST7789', 'ILI9341']": ("fallthrough", "ili9341"), "ST7735S": ("own", "st7735"),
           "GC9107": ("own", "gc9107"), "GC9309": ("refused", "unknown"),
           "['ST7735S', 'ILI9341']": ("fallthrough", "ili9341"), "HX8357D": ("own", "hx8357d"), "HX8357": ("fallthrough", "ili9341"),
           "HX8357B": ("fallthrough", "ili9341"), "SH1107": ("refused", "unknown"), "SSD1351": ("own", "ssd1351"),
           "SSD1963": ("own", "ssd1963")}



failures = []


def check(ok, what):
    if not ok:
        failures.append(what)


def panel_carried():
    """The families of the driver table rows the panel's switches leave on."""
    on = lcdgolden.switches_on("panel")
    return [family.lower() for switch, family, _, _ in lcdgolden.table_rows() if switch in on]


# Rows built by dcs_panel_new from a table of board_io_sequences.c, not by an esp_lcd_new_panel_* component (HW-165).
TABLE_DRIVEN = {"hx8357d", "ssd1963", "ssd1351", "gc9107"}


def constructor_of(driver):
    return "dcs_panel_new" if driver in TABLE_DRIVEN else driver


def constructors_referenced(directory, flags):
    """The esp_lcd_new_panel_* functions and dcs_panel_new board_io_panel.c, built with `flags`, calls; epd_panel_new stands for both e-paper rows."""
    target = Path(directory) / "board_io_panel.o"
    subprocess.run(["cc", "-c", "-std=gnu11", "-Wall", "-Werror", "-DESP_PLATFORM", f"-I{ROOT / 'probe/test/host/idf'}",
                    f"-I{COMPONENT / 'include'}", *flags, "-o", str(target), str(COMPONENT / "board_io_panel.c")], check=True)
    symbols = subprocess.run(["nm", "-u", str(target)], capture_output=True, text=True, check=True).stdout
    return set(re.findall(r"esp_lcd_new_panel_(\w+)", symbols)) | set(re.findall(r"\b(epd_panel_new|dcs_panel_new)\b", symbols))


def expander_row_linked(directory, flags):
    """HW-161: whether board_io_select.c, built as on ESP-IDF with `flags`, holds the 6416 expander name."""
    target = Path(directory) / "board_io_select.o"
    subprocess.run(["cc", "-c", "-std=gnu11", "-Wall", "-Werror", "-DESP_PLATFORM", f"-I{ROOT / 'probe/test/host/idf'}",
                    f"-I{COMPONENT / 'include'}", *flags, "-o", str(target), str(COMPONENT / "board_io_select.c")], check=True)
    return b"6416\0" in target.read_bytes()


def check_switches_drop_code(directory, rows):
    """HW-97: with every switch on each constructor is called; a switch off drops its driver, the e-paper pair together."""
    every = lcdgolden.switch_flags("panel")
    lcd_drivers = {constructor_of(driver) for _, _, buses, driver in rows if "BOARD_IO_BUS_EPD" not in buses}
    check(constructors_referenced(directory, every) == lcd_drivers | {"epd_panel_new"},
          "with every switch on, board_io_panel.c calls each row's constructor")
    for switch, _, buses, driver in rows:
        without = [flag for flag in every if flag != f"-DCONFIG_{switch}=1"]
        if "BOARD_IO_BUS_EPD" not in buses:
            others = {constructor_of(other) for _, _, _, other in rows if other != driver}
            check(constructor_of(driver) in others or constructor_of(driver) not in constructors_referenced(directory, without), f"{switch} off still links {driver}")
    epd_switches = [switch for switch, _, buses, _ in rows if "BOARD_IO_BUS_EPD" in buses]
    nothing = [flag for flag in every if flag[len("-DCONFIG_"):-2] not in epd_switches]
    check("epd_panel_new" not in constructors_referenced(directory, nothing), "both e-paper switches off still link epd_panel_new")


def check_switches(directory):
    """HW-97: a switch per row, a row per switch, a QSPI row under the bus switch, and a switch off drops the driver."""
    switches, rows = lcdgolden.kconfig_switches(), lcdgolden.table_rows()
    row_switches = {switch for switch, _, _, _ in rows}
    other = lcdgolden.ROWLESS_SWITCHES
    off = {"BOARD_IO_STORAGE",   # HW-220: no probe test reads a card, so only an image with a storing feature turns it on
           "BOARD_IO_DRIVER_EPD_PARALLEL"}   # HW-248: no driver table row; only a class whose board names such a panel turns it on
    check(set(switches) == row_switches | other | off,
          f"Kconfig switches {sorted(set(switches) ^ (row_switches | other | off))} have no row, or a row no switch")
    kconfig = (COMPONENT / "Kconfig").read_text()
    check(kconfig.count("default y") == len(switches) - len(off) and kconfig.count("default n") == len(off),
          "every board_io switch but the storage and parallel e-paper ones defaults to on")
    root = COMPONENT.parent.parent   # @req HW-40 @req HW-66: the SPI touch drivers are on in the probe and in the panel classes that name one, by flag and never by chip
    on = sorted(path.name for path in (root / "panel").glob("sdkconfig*") if "CONFIG_BOARD_IO_TOUCH_SPI=y" in path.read_text().splitlines())
    check(on == ["sdkconfig.defaults.esp32s3", "sdkconfig.esp32-4mb"], f"the SPI touch drivers are on in {on}, expected the ESP32-S3's images and sdkconfig.esp32-4mb")
    check("# CONFIG_BOARD_IO_TOUCH_SPI is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(), "the panel leaves the SPI touch drivers off by default")
    check("# CONFIG_BOARD_IO_DRIVER_SSD1683_CASCADE is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines()
          and "BOARD_IO_DRIVER_SSD1683_CASCADE" in lcdgolden.switches_on("probe"),
          "the probe carries the SSD1683 cascade and the panel leaves it off by default")   # @req HW-236
    check("CONFIG_BOARD_IO_TOUCH_SPI=y" in (root / "probe/sdkconfig.defaults").read_text().splitlines(), "the probe carries every SPI touch driver")
    check("# CONFIG_BOARD_IO_EXPANDER_PCAL6416 is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(),
          "the panel leaves the PCAL6416A name row off by default")   # @req HW-161
    check(expander_row_linked(directory, []) is False and expander_row_linked(directory, ["-DCONFIG_BOARD_IO_EXPANDER_PCAL6416=1"]) is True,
          "CONFIG_BOARD_IO_EXPANDER_PCAL6416 adds and drops the 6416 name row")
    for motion in ("BMI270", "LSM6DS", "QMI8658", "ICM42670", "KXTJ3", "BMA530"):   # @req DEV-44
        check(f"# CONFIG_BOARD_IO_MOTION_{motion} is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(), f"the panel leaves the {motion} driver off by default")
    check("# CONFIG_BOARD_IO_EPD_GREY4 is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(),
          "the panel leaves the UC8179 four-grey waveform off by default")   # @req HW-207
    check("# CONFIG_BOARD_IO_EXPANDER_CH32V003 is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(), "the panel leaves the CH32V003 driver off by default")   # @req HW-161
    check("# CONFIG_BOARD_IO_EXPANDER_M5STACK is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(),
          "the panel leaves the M5IOE1 and M5PM1 rows off by default")   # @req HW-161
    check("# CONFIG_BOARD_IO_SHIFT_REGISTER is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(), "the panel leaves the shift-register latch off by default")   # @req HW-231
    check("# CONFIG_BOARD_IO_EPD_POWER is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(), "the panel leaves the e-paper PMIC driver off by default")   # @req HW-237
    check("# CONFIG_BOARD_IO_BUZZER is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(), "the panel leaves the buzzer driver off by default")   # @req HW-226
    check("# CONFIG_BOARD_IO_LED_STRIP is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(), "the panel leaves the WS2812 driver off by default")   # @req HW-172
    check("# CONFIG_BOARD_IO_EXPANDER_MCP23017 is not set" in (root / "panel/sdkconfig.defaults").read_text().splitlines(), "the panel leaves the MCP23017 driver off by default")   # @req HW-161
    for switch, family, buses, _ in rows:
        quad = "BOARD_IO_BUS_QSPI" in buses
        check(quad == ("BOARD_IO_BUS_QSPI" in switches.get(switch, [])), f"{family}: on QSPI exactly when under BOARD_IO_BUS_QSPI")
    check_switches_drop_code(directory, rows)
    probe = {driver for switch, _, buses, driver in rows if switch in lcdgolden.switches_on("probe")}
    check(probe and {driver for _, _, buses, driver in rows if "QSPI" in buses} <= probe,
          f"the probe opens the QSPI bus and links every QSPI row: {sorted(probe)}")


EPD_TEST = COMPONENT / "test" / "test_board_io_epd.c"
EPD_STUB = COMPONENT / "test" / "epd_stub"


def epd_compile(flags, *extra):
    """epd_panel.c against the fakes in epd_stub/ (a virtual clock, a BUSY pin, a timer, the io); extra: more cc arguments."""
    return ["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{EPD_STUB}", f"-I{COMPONENT / 'include'}", *flags, *extra]


def epd_trace(directory, *switches):
    """HW-97: epd_panel.c's command, GPIO and settle-time trace equals the one taken before it moved into board_io, with `switches` on too."""
    program = Path(directory) / "epd_trace"
    on = [f"-DCONFIG_{switch}=1" for switch in ("BOARD_IO_DRIVER_SSD1683", "BOARD_IO_DRIVER_UC8179", "BOARD_IO_DRIVER_SSD1677",
                                                "BOARD_IO_EPD_GREY4", "BOARD_IO_DRIVER_SSD1683_CASCADE",
                                                "BOARD_IO_DRIVER_JD79676", "BOARD_IO_DRIVER_IT8951", *switches)]
    subprocess.run(epd_compile(on, "-O1", "-o", str(program), str(EPD_TEST), str(EPD_STUB / "epd_stub.c"),
                               str(COMPONENT / "epd_panel.c"), str(COMPONENT / "epd_colour.c")), check=True)
    run = subprocess.run([str(program)], capture_output=True, text=True)
    check(run.returncode == 0, f"test_board_io_epd: {run.stderr.strip()}")
    golden = (COMPONENT / "test" / "golden" / "epd.trace").read_text()
    if run.stdout != golden:
        first = next((number for number, (new, old) in enumerate(zip(run.stdout.splitlines(), golden.splitlines()), 1)
                      if new != old), min(len(run.stdout.splitlines()), len(golden.splitlines())) + 1)
        check(False, f"the e-paper trace differs from golden/epd.trace at line {first}")
    return len(golden.splitlines())


def epd_text_bytes(directory, flags):
    """The code size of epd_panel.c built for size with `flags`."""
    target = Path(directory) / "epd_panel.o"
    subprocess.run(epd_compile(flags, "-Os", "-c", "-o", str(target), str(COMPONENT / "epd_panel.c")), check=True)
    return int(subprocess.run(["size", str(target)], capture_output=True, text=True, check=True).stdout.splitlines()[1].split()[0])


EPD_COLOUR_TEST = COMPONENT / "test" / "test_board_io_epd_colour.c"


def epd_colour_run(directory, colour_source=COMPONENT / "epd_colour.c", panel_source=COMPONENT / "epd_panel.c"):
    """HW-251: test_board_io_epd_colour.c on the fakes, with epd_colour.c and epd_panel.c or a mutated copy; (exit code, output)."""
    program = Path(directory) / "epd_colour"
    on = [f"-DCONFIG_{switch}=1" for switch in ("BOARD_IO_DRIVER_SSD1683", "BOARD_IO_DRIVER_UC8179", "BOARD_IO_DRIVER_EPD_COLOUR")]
    subprocess.run(epd_compile(on, "-O1", f"-I{COMPONENT}", "-o", str(program), str(EPD_COLOUR_TEST), str(EPD_STUB / "epd_stub.c"),
                               str(panel_source), str(colour_source)), check=True)
    run = subprocess.run([str(program)], capture_output=True, text=True)
    return run.returncode, run.stdout + run.stderr


# @req HW-251. SHA-256 of what each board's glass is sent for a start and one frame. The five vendor tables that came back were recorded
# from 7b44187b~1's epd_colour.c, the others and the `_datasheet` one from d8c447d1's.
EPD_COLOUR_SENT = {
    "paperlesspaper_openpaper_7": "b52e5e8bb08fafaf4c1cfab4b58cfbd7c9b12567a8521f1b3ab1f92060d008d5",
    "soldered_inkplate_6color": "85a03faa7d2d274834f4aed71f6e8f77af577c8887f139124a7773a86525599f",
    "gooddisplay_esp32_133c02": "1d684b63b369969034b21ef9abf0e127ee88023932d4216770d1b80855af43c7",
    "soldered_inkplate_13spectra": "61411595e3a2337f8f4e8cf466725ae9cc0c931fa6024d4433904c6a03549147",
    "paperlesspaper_openpaper_l": "4d730d9974945aa39bb0e26972993d61ae7344330aa38b2bf133a48a05aeec58",
    "seeed_reterminal_e1002": "ddf22793c95160e72f3360f6207f7f96ea8f59a5f54cf8734425ff271b4d3ee8",
    "seeed_ee04_73e6": "ddf22793c95160e72f3360f6207f7f96ea8f59a5f54cf8734425ff271b4d3ee8",
    "waveshare_photopainter_73": "b4290013b5652e72f7a994c8926ae1169003cf232b961fc30e83986661b75afc",
    "waveshare_epaper_73f": "0ec1eacd16901b71e8a3eb683fb8ba09d68bb676bb4a7e4070dbd4786b214bb4",
    "seeed_reterminal_e1004": "9dcdd050e42099d61ffb133e651c1b7c10f0fc2ae7ca7b33c0dbde2bda3346fc",
    "seeed_ee02": "e92cdc79e056cc7411969d129bcf2b89904b29af3ff81d6502ab1a83a5023d41",
    "soldered_inkplate_6color_datasheet": "7c3e1ec13b0e3ab99d5363d6caa37d1cc7daf91220eb26c787752a343e0cfb61",
    "waveshare_133e6": "cdfa2b6ed62ef07925fd2adc6183b4936493f48c997b69cf10e8eeb8136e8f9a",
}
TOUCH_BAR_SETTINGS = "a147a1d8c38d0a3e9911510c8bf4548c1481b1eb5ce2b16ee7a65d4ba586e7ca"   # the bytes of SETTINGS at 7b44187b~1


def check_epd_colour_sent(directory):
    """HW-251 @req HW-260: every colour board is sent the recorded bytes, and the TRMNL X's bar settings are the recorded ones."""
    run = subprocess.run([str(Path(directory) / "epd_colour"), "sequences"], capture_output=True, text=True, check=True)
    sent = {board: hashlib.sha256(rest.encode()).hexdigest() for board, rest in (line.split(" ", 1) for line in run.stdout.splitlines())}
    changed = sorted(board for board in {*sent, *EPD_COLOUR_SENT} if sent.get(board) != EPD_COLOUR_SENT.get(board))
    check(not changed, f"sent other bytes than recorded: {changed}")
    table = re.search(r"SETTINGS\[\] = \{(.*?)\};", (COMPONENT / "board_io_touch_bar.c").read_text(), re.S).group(1)
    words = re.sub(r"/\*.*?\*/", "", table, flags=re.S).replace("SYSTEM_CONTROL", "0xC0").replace("CONTROL_LOW_POWER", "0x10")
    settings = bytes(int(word, 0) for word in re.findall(r"\w+", words))
    check(hashlib.sha256(settings).hexdigest() == TOUCH_BAR_SETTINGS, "the touch bar's settings are not the recorded ones")


def check_epd_colour(directory):
    """HW-251: every colour table equals its board document's bytes, and the test fails when one byte of a table moves."""
    code, output = epd_colour_run(directory)
    check(code == 0, f"test_board_io_epd_colour: {output.strip()}")
    check_epd_colour_sent(directory)
    source = (COMPONENT / "epd_colour.c").read_text()
    for name, old, new in (("a vendor byte", "ED2208_BOOSTERS(0x16, 0x25)", "ED2208_BOOSTERS(0x17, 0x25)"),
                           ("a master-only step sent to both", "0xa5, MASTER | 3", "0xa5, 3"),
                           ("a second chip select", '"seeed_ee02", PROFILE_T133A01, 41', '"seeed_ee02", PROFILE_T133A01, 40')):
        check(source.count(old) == 1, f"the epd_colour mutant for {name} no longer applies")
        mutant = Path(directory) / "epd_colour_mutant.c"
        mutant.write_text(source.replace(old, new))
        check(epd_colour_run(directory, mutant)[0] != 0, f"test_board_io_epd_colour does not see {name} change")
    panel = (COMPONENT / "epd_panel.c").read_text()
    old = "cmd >= 0 && cmd != EPD_COLOUR_DATA_START) {"
    check(panel.count(old) == 1, "the epd_panel mutant for a data phase split over chip select frames no longer applies")
    mutant = Path(directory) / "epd_panel_mutant.c"
    mutant.write_text(panel.replace(old, "cmd >= 0) {"))
    check(epd_colour_run(directory, panel_source=mutant)[0] != 0, "test_board_io_epd_colour does not see a data phase leave its frame")
    print(f"{output.strip().splitlines()[-1]}; 4 mutants caught; {check_epd_colour_rows()} board rows match their reference entries")


def check_epd_colour_rows():
    """HW-251: each board row of epd_colour.c matches its reference entry: the glass size, the ink set and the second chip select."""
    source = (COMPONENT / "epd_colour.c").read_text()
    profiles = {name: (int(width), int(height), codes == "ACEP_CODES", dual == "true") for name, codes, width, height, dual in
                re.findall(r"\[(PROFILE_\w+)\] = \{[^}]*?(SPECTRA_CODES|ACEP_CODES), (\d+), (\d+), \d+, (true|false),", source)}
    rows = re.findall(r'\{"(\w+)", (PROFILE_\w+), (-?\d+)\}', source)
    check(len(profiles) == source.count("[PROFILE_") and rows, f"epd_colour.c's tables are not read: {len(profiles)} profiles, {len(rows)} rows")
    for board, profile, second in rows:
        entry = yaml.safe_load((ROOT / "boards/reference/boards" / f"{board}.yaml").read_text())
        width, height, seven, dual = profiles[profile]
        panel = entry["panel"]
        selects = {each["name"]: each["pin"] for each in entry.get("other") or [] if "chip_select" in str(each.get("name"))}
        check((panel["width"], panel["height"]) == (width, height), f"{board}: the reference glass is {panel['width']}x{panel['height']}, {profile} {width}x{height}")
        check(panel.get("gamut") in ((None, "acep_7") if seven else ("spectra_6", "waveshare_e6")), f"{board}: gamut {panel.get('gamut')} on {profile}")
        check(selects.get("epd_chip_select_slave", -1) == int(second) and dual == (int(second) >= 0),
              f"{board}: second chip select {second}, the reference entry {selects}")
    return len(rows)


def check_epd(directory):
    """HW-97 @req HW-228 @req HW-241 @req HW-251: the e-paper trace, with the colour switch off and on, each controller's switch taking its code out of the object, and the JD79676 switch
    off leaving the object the panel images build (SSD1683 and UC8179) byte for byte as it was."""
    lines = epd_trace(directory)
    check(epd_trace(directory, "BOARD_IO_DRIVER_EPD_COLOUR") == lines, "the colour switch changes the other controllers' trace")
    switches = {name: f"-DCONFIG_BOARD_IO_DRIVER_{name}=1" for name in ("SSD1683", "UC8179", "SSD1677", "SSD1683_CASCADE", "JD79676", "IT8951", "EPD_COLOUR")}
    switches["GREY4"] = "-DCONFIG_BOARD_IO_EPD_GREY4=1"   # @req HW-207
    every_bytes = epd_text_bytes(directory, list(switches.values()))
    without = {name: epd_text_bytes(directory, [flag for other, flag in switches.items() if other != name]) for name in switches}
    check(all(size < every_bytes for size in without.values()),
          f"a switch off leaves epd_panel.c as large: all {every_bytes}, without each {without}")
    print(f"epd trace: {lines} lines identical; epd_panel.c text {every_bytes} bytes, "
          + ", ".join(f"without {name} {size}" for name, size in without.items()))
    check_epd_colour(directory)
    program = Path(directory) / "epd_cascade"   # @req HW-236: the cascade's RAM equals the vendor's for the same pictures
    subprocess.run(epd_compile([], "-O1", "-o", str(program), str(COMPONENT / "test" / "test_board_io_epd_cascade.c")), check=True)
    run = subprocess.run([str(program)], capture_output=True, text=True)
    check(run.returncode == 0, f"test_board_io_epd_cascade: {run.stderr.strip()}")


def check_ssd1677_part(program):
    """HW-205: a name with one of SSD1677 and SSD2677 drives that part unread; both (or neither) leave it to the chip id."""
    expected = {"SSD1677": "ssd1677", "SE8350 / SSD1677": "ssd1677", "ssd2677": "ssd2677", "SSD1677 / SSD2677": "chip_id",
                "SSD2677 or SSD1677": "chip_id", "UC8179": "chip_id"}
    answer = classify(program, list(expected), "ssd1677_part")
    for name, part in expected.items():
        check(answer.get(name) == (part,), f"{name!r} names the SSD1677 row's part {answer.get(name)}, not {part}")


EPD_PARALLEL_TEST = COMPONENT / "test" / "test_board_io_epd_parallel.c"
# Each slip must turn test_board_io_epd_parallel.c red: (what, file, text, replacement).
EPD_PARALLEL_MUTANTS = (
    ("mirror x ignored in the lookup", "include/epd_waveform.h", "mirror_x ? second << 2 | first : first << 2 | second",
     "mirror_x ? first << 2 | second : first << 2 | second"),
    ("no latch before a row", "epd_parallel.c", "        set_line(panel, EPD_PARALLEL_LINE_LATCH, config->latch, 1);\n", ""),
    ("supplies raised in reverse", "epd_parallel.c", "gpio_set_level(config->enable[enable], 1);", "gpio_set_level(config->enable[config->enables - 1 - enable], 1);"),
    ("a stuck row not stopped", "epd_parallel.c", "        panel->failed = true;   /* the LCD peripheral", "        (void) 0;   /* the LCD peripheral"),
    ("padding counted in bytes on a 16-bit bus", "epd_parallel.c", "config->line_padding_clocks * config->bus_width / 8", "config->line_padding_clocks"),
)


def epd_parallel_run(directory, name, replaced=None):
    """test_board_io_epd_parallel.c with epd_parallel.c and epd_waveform.h, or a copy where `replaced` = (file, old, new) holds a slip."""
    sources, include = Path(directory) / name, COMPONENT / "include"
    sources.mkdir()
    driver = sources / "epd_parallel.c"
    driver.write_text((COMPONENT / "epd_parallel.c").read_text())
    (sources / "epd_waveform.h").write_text((include / "epd_waveform.h").read_text())
    if replaced:
        target = sources / Path(replaced[0]).name
        text = target.read_text()
        check(text.count(replaced[1]) == 1, f"{name}: the mutation target {replaced[1]!r} is not there exactly once")
        target.write_text(text.replace(replaced[1], replaced[2]))
    program = sources / "run"
    build = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{sources}", f"-I{COMPONENT / 'test' / 'epd_parallel_stub'}",
                            f"-I{EPD_STUB}", f"-I{include}", f"-I{ROOT / 'probe/test/host/idf'}", "-O1", "-o", str(program), str(EPD_PARALLEL_TEST), str(EPD_STUB / "epd_stub.c"),
                            str(driver)], capture_output=True, text=True)
    if build.returncode:
        return None, build.stderr
    run = subprocess.run([str(program)], capture_output=True, text=True)
    return run.returncode, run.stdout + run.stderr


def check_epd_parallel(directory):
    """HW-248: the parallel e-paper driver's rows, lines and supplies on the host, and each slip of EPD_PARALLEL_MUTANTS caught by a
    test that built, never by a build that broke."""
    passed, said = epd_parallel_run(directory, "epd_parallel")
    check(passed == 0, f"test_board_io_epd_parallel: {said.strip()[-3000:]}")
    caught = 0
    for index, (what, file, old, new) in enumerate(EPD_PARALLEL_MUTANTS):
        code, said = epd_parallel_run(directory, f"epd_parallel_mutant{index}", (file, old, new))
        check(code is not None, f"epd_parallel: the slip '{what}' does not build: {said.strip()[-500:]}")
        check(code != 0, f"epd_parallel: {what} is not caught")
        caught += bool(code)
    print(f"epd parallel: host test exit {passed}, {caught} of {len(EPD_PARALLEL_MUTANTS)} slips caught")


DCS_TEST = COMPONENT / "test" / "test_board_io_dcs.c"
GOLDEN = COMPONENT / "test" / "golden"


def dcs_run(directory, name, panel_source=None, sequences_source=None):
    """test_board_io_dcs.c built with dcs_panel.c and board_io_sequences.c (or a mutated copy of either) on the fakes of epd_stub/; its output."""
    program = Path(directory) / name
    subprocess.run(epd_compile([], "-O1", "-o", str(program), str(DCS_TEST), str(EPD_STUB / "epd_stub.c"),
                               str(panel_source or COMPONENT / "dcs_panel.c"), str(sequences_source or COMPONENT / "board_io_sequences.c")), check=True)
    run = subprocess.run([str(program)], capture_output=True, text=True)
    check(run.returncode == 0, f"{name}: exit {run.returncode}")
    return run.stdout


def mutated(directory, name, old, new):
    """A copy of a board_io source with `old` replaced once by `new`; a mutation that matches nothing fails the test instead of proving it."""
    source = (COMPONENT / name).read_text()
    check(source.count(old) == 1, f"{name}: the mutation target {old!r} is not there exactly once")
    copy = Path(directory) / ("mutant_" + name)
    copy.write_text(source.replace(old, new, 1))
    return copy


RGB666_SLIPS = (
    ("zero fill instead of bit replication", " | ((pixel >> 13) & 0x04)", ""),
    ("every slice queued as colour data", "row < y_end ? esp_lcd_panel_io_tx_param", "row < 0 ? esp_lcd_panel_io_tx_param"),
    ("the row gap dropped", "row + panel->gap_y, row + rows - 1 + panel->gap_y", "row, row + rows - 1"),
    ("the 120 ms after a reset dropped", "    vTaskDelay(pdMS_TO_TICKS(BOARD_IO_RGB666_RESET_WAIT_MS));\n", ""),
    ("the buffer written before the queued slice has drained", "    const uint16_t *from = color_data;\n",
     "    const uint16_t *from = color_data;\n    panel->staging[0] ^= 0xFF;\n"),
)


def rgb666_run(directory, name, source):
    program = Path(directory) / name
    built = subprocess.run(epd_compile(["-DCONFIG_BOARD_IO_DRIVER_ILI9488_SPI=1"], "-O1", "-o", str(program), str(COMPONENT / "test" / "test_board_io_rgb666.c"),
                                       str(EPD_STUB / "epd_stub.c"), str(source)), capture_output=True, text=True)
    check(built.returncode == 0, f"{name} does not build: {built.stderr[-800:]}")
    return subprocess.run([str(program)], capture_output=True, text=True) if built.returncode == 0 else None


def rgb666_clocks(directory, switch):
    """The one-wire SPI clock board_io_display.h gives an ILI9488 and an ST7789, built with the 18-bit row's switch at `switch`."""
    source, program = Path(directory) / f"clock{switch}.c", Path(directory) / f"clock{switch}"
    source.write_text('#include <stdio.h>\n#include "board_io_display.h"\nint main(void)\n{\n    printf("%d %d", '
                      'board_io_spi_pclk_hz(BOARD_IO_PANEL_ILI9488), board_io_spi_pclk_hz(BOARD_IO_PANEL_ST7789));\n    return 0;\n}\n')
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-DESP_PLATFORM", f"-DCONFIG_BOARD_IO_DRIVER_ILI9488_SPI={switch}",
                    f"-I{ROOT / 'probe/test/host/idf'}", f"-I{COMPONENT / 'include'}", "-o", str(program), str(source)], check=True)
    return subprocess.run([str(program)], capture_output=True, text=True, check=True).stdout


def rgb666_pixel_cost(directory):
    """The join slack of a one-wire SPI board at 16 bits and at 18: a 24-bit pixel at 20 MHz is three times as dear."""
    source, program = Path(directory) / "cost.c", Path(directory) / "cost"
    source.write_text('#include <stdio.h>\n#include "board_io_flush_cost.h"\nint main(void)\n{\n'
                      '    board_io_flush_board_t board = {.bus = BOARD_IO_FLUSH_SPI, .cpu_mhz = 240, .cpu = BOARD_IO_CPU_XTENSA, .overlapped = true};\n'
                      '    unsigned narrow = board_io_join_slack_px(&board);\n    board.bus = BOARD_IO_FLUSH_SPI_18BIT;\n'
                      '    printf("%u %u", narrow, (unsigned) board_io_join_slack_px(&board));\n    return 0;\n}\n')
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", f"-I{COMPONENT / 'include'}", "-o", str(program), str(source),
                    str(COMPONENT / "board_io_flush_cost.c")], check=True)
    return [int(word) for word in subprocess.run([str(program)], capture_output=True, text=True, check=True).stdout.split()]


def check_rgb666(directory):
    """HW-283: the 18-bit pixels of every RGB565 value, the slices a flush goes out in, and each slip of RGB666_SLIPS caught."""
    run = rgb666_run(directory, "rgb666", COMPONENT / "board_io_rgb666.c")
    check(run is not None and run.returncode == 0, f"test_board_io_rgb666: {run and run.stdout[-1500:]}")
    for index, (what, old, new) in enumerate(RGB666_SLIPS):
        slipped = rgb666_run(directory, f"rgb666_slip{index}", mutated(directory, "board_io_rgb666.c", old, new))
        check(slipped is not None and slipped.returncode != 0, f"rgb666: {what} is not caught")
    clocks = [rgb666_clocks(directory, switch) for switch in (1, 0)]
    check(clocks == ["20000000 40000000", "40000000 40000000"], f"rgb666: the SPI clocks with the switch on and off are {clocks}")
    narrow, wide = rgb666_pixel_cost(directory)
    # band 85000 instructions at 240 MHz + 36 us of commands = 390166 ns, over 400 ns and 1200 ns a pixel
    check((narrow, wide) == (975, 325), f"rgb666: the join slack at 16 and 18 bits is {narrow} and {wide}")
    print(run.stdout.strip() if run else "rgb666: did not build")


def check_dcs(directory):
    """HW-165: dcs_panel.c sends a table byte for byte with its pauses; each table equals the bytes read out of its pinned source; a changed byte, a lost pause and a skipped step each fail."""
    fresh = dcs_run(directory, "dcs_trace")
    golden = (GOLDEN / "dcs.trace").read_text()
    check(fresh == golden, "dcs_panel.c's trace differs from golden/dcs.trace")
    check(fresh.count("init_matches_table 1") == 4 and "init_matches_table 0" not in fresh, "what dcs_panel.c sent is not the table")
    for name in ("hx8357d", "ssd1963", "ssd1351", "gc9107"):
        sequence = [line for line in (GOLDEN / f"{name}.sequence").read_text().splitlines() if line.startswith("tx ")]
        section = re.search(rf"^== {name}\n(.*?)^(?:== |-- |init_matches)", fresh + "-- \n", re.M | re.S).group(1)
        table = section.splitlines()[1:1 + len(sequence)]
        check(table == sequence, f"{name}: board_io_sequences.c differs from golden/{name}.sequence, the bytes of its pinned source")
    flipped = mutated(directory, "board_io_sequences.c", "BOARD_IO_STEP(0xB6, 0, 0x25)", "BOARD_IO_STEP(0xB6, 0, 0x26)")
    check(dcs_run(directory, "dcs_flipped", sequences_source=flipped) != golden, "a changed table byte is not caught")
    source_wait = mutated(directory, "board_io_sequences.c", "BOARD_IO_STEP(0xE0, 100, 0x01)", "BOARD_IO_STEP(0xE0, 10, 0x01)")
    check(dcs_run(directory, "dcs_source_wait", sequences_source=source_wait) != golden, "the datasheet's PLL wait turned back into the source's 10 ms is not caught")
    wrong_write = mutated(directory, "dcs_panel.c", ".write = 0x5C", ".write = 0x2C")
    check(dcs_run(directory, "dcs_wrong_write", panel_source=wrong_write) != golden, "the SSD1351 write command turned into the DCS one is not caught")
    no_enable = mutated(directory, "board_io_sequences.c", "    BOARD_IO_STEP(0xFE, 0),\n", "")
    check(dcs_run(directory, "dcs_no_enable", sequences_source=no_enable) != golden, "the GC9107 table without the inter register enable is not caught")
    library_bytes = mutated(directory, "board_io_sequences.c", "BOARD_IO_STEP(0xB0, 0, 0x68, 0x01)", "BOARD_IO_STEP(0xB0, 0, 0x68)")
    check(dcs_run(directory, "dcs_library_bytes", sequences_source=library_bytes) != golden, "the library's B0 without OSC_EN is not caught")
    no_pause = mutated(directory, "dcs_panel.c", "        pause_ms(step.pause_ms);\n", "")
    check(dcs_run(directory, "dcs_no_pause", panel_source=no_pause) != golden, "a lost pause is not caught")
    skipped = mutated(directory, "dcs_panel.c", "*at = dcs->init, *end = at + dcs->init_size;",
                      "*at = dcs->init + BOARD_IO_STEP_HEAD + dcs->init[1], *end = dcs->init + dcs->init_size;")
    check("init_matches_table 0" in dcs_run(directory, "dcs_skipped", panel_source=skipped), "a skipped first step is not caught")

MAP_TEST = COMPONENT / "test" / "test_board_io_expander_map.c"


SHIFT_TEST = COMPONENT / "test" / "test_board_io_shift_register.c"


def check_shift_register(directory):
    """HW-231: the latch engine against a 74HCT4094 model passes, and each slip put into a copy of it turns the test red."""
    source = (COMPONENT / "board_io_shift_register.c").read_text()

    def run_with(text, name):
        copy = Path(directory) / f"{name}.c"
        copy.write_text(text)
        program = Path(directory) / name
        built = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{COMPONENT}", f"-I{COMPONENT / 'include'}", "-o", str(program),
                                str(SHIFT_TEST), str(copy)], capture_output=True, text=True)
        return built.returncode == 0 and subprocess.run([str(program)], capture_output=True).returncode == 0

    check(run_with(source, "shift_register"), "test_board_io_shift_register fails")
    for what, old, new in (("QP0 is clocked in first", "int output = BOARD_IO_SHIFT_OUTPUTS - 1; output >= 0; output--",
                            "int output = 0; output < BOARD_IO_SHIFT_OUTPUTS; output++"),
                           ("the strobe stays high while clocking", "BOARD_IO_SHIFT_STROBE, false", "BOARD_IO_SHIFT_STROBE, true"),
                           ("data is set after the clock rises", "wire.drive(wire.context, BOARD_IO_SHIFT_CLOCK, false);",
                            "wire.drive(wire.context, BOARD_IO_SHIFT_CLOCK, true);"),
                           ("a role is set on the wrong output", "1u << output", "1u << role"),
                           ("a role named twice is taken", "if (role < 0 || output_of[role] >= 0) {", "if (role < 0) {"),
                           ("a ninth output is taken", "if (output == BOARD_IO_SHIFT_OUTPUTS ||", "if (output > BOARD_IO_SHIFT_OUTPUTS ||"),
                           ("the strobe ends low", "BOARD_IO_SHIFT_STROBE, true);\n}", "BOARD_IO_SHIFT_STROBE, false);\n}")):
        check(old in source, f"shift register mutant '{what}' no longer applies")
        check(not run_with(source.replace(old, new, 1), "shift_register_mutant"), f"shift register mutant survives: {what}")


def check_expander_map(directory):
    """HW-161: the register-bank engine's I2C bytes for a role set equal golden/expander.trace, and each map row has a chip token and a driver row."""
    program = Path(directory) / "expander_map"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{COMPONENT / 'include'}", "-o", str(program), str(MAP_TEST),
                    str(COMPONENT / "board_io_expander_map.c")], check=True)
    run = subprocess.run([str(program)], capture_output=True, text=True)
    check(run.returncode == 0, f"test_board_io_expander_map: exit {run.returncode}")
    golden = (COMPONENT / "test" / "golden" / "expander.trace").read_text()
    if run.stdout != golden:
        first = next((number for number, (new, old) in enumerate(zip(run.stdout.splitlines(), golden.splitlines()), 1)
                      if new != old), min(len(run.stdout.splitlines()), len(golden.splitlines())) + 1)
        check(False, f"the expander trace differs from golden/expander.trace at line {first}")
    check_helper_reference(run.stdout)
    maps = table_rows("board_io_expander_map.c", "MAPS", r"\.kind = BOARD_IO_EXPANDER_(\w+)")
    opens = table_rows("board_io_expander.c", "EXPANDER_DRIVERS", r"\{BOARD_IO_EXPANDER_(\w+), (?:mapped_open|m5_open), \w+\}")
    check(sorted(maps) == sorted(opens), f"register maps {maps} against the drivers that open them {opens}")
    # HW-161: a slip in the register-less form (PCF8574) changes the golden trace or the exit code.
    for what, old, new in (("the port does not start high", ".port = 0xFF", ".port = 0x00"),
                           ("a high level clears the pin", "(uint8_t) (chip->port | 1u << pin) : (uint8_t) (chip->port & ~(1u << pin))",
                            "(uint8_t) (chip->port & ~(1u << pin)) : (uint8_t) (chip->port | 1u << pin)"),
                           ("a refused write is remembered", "chip->port = result ? chip->port : port;", "chip->port = port;"),
                           ("an absent chip is taken for present", "return wire.present(wire.context);", "(void) wire; return 0;"),
                           ("pin 8 is taken for a pin", "if (pin < 0 || pin >= 8) {", "if (pin < 0 || pin >= 16) {")):
        check(map_mutant_caught(directory, old, new, golden), f"register-less mutant not caught: {what}")
    # HW-161: a slip in the M5IOE1 and M5PM1 steps changes the golden trace or the exit code.
    for what, old, new in (("a pin stays open-drain", "drive_register + pin / 8), (uint8_t) (1u << (pin % 8))", "drive_register + pin / 8), (uint8_t) 0"),
                           ("an M5PM1 pin keeps its function", "if (M5_CHIPS[row].function_register >= 0) {", "if (0) {"),
                           ("a failed step is not tried again", "chip->pins_prepared |= result ? 0 : bit;", "chip->pins_prepared |= bit;"),
                           ("any part is an M5IOE1", "(value | output_high) & 0xC0", "(value | output_high) & 0"),
                           ("a sleeping chip is not woken", "result = result ? wire.read(wire.context, first, &value) : 0;", ""),
                           ("a reserved pin is driven", "pin >= M5_CHIPS[row].pins", "pin >= 16"),
                           ("the strap range ends early", "strap <= BOARD_IO_M5IOE1_STRAP_LAST", "strap < BOARD_IO_M5IOE1_STRAP_LAST"),
                           ("idle sleep stays on", "register_write(chip, M5_CHIPS[row].i2c_config_register, 0x00)", "0")):
        check(map_mutant_caught(directory, old, new, golden), f"M5 mutant not caught: {what}")
    check_expander_switch(directory, "M5STACK", "the M5 rows", r"board_io_m5_set|board_io_m5ioe1_address|m5ioe1|M5PM1")
    # HW-161: a slip in the STC8H1K28 helper's commands changes the golden trace or the exit code.
    for what, old, new in (("V1.2 lights a step from dark without its full byte", "REVISION_1_2_STEPS, sizeof REVISION_1_2_STEPS, true}", "REVISION_1_2_STEPS, sizeof REVISION_1_2_STEPS, false}"),
                           ("V1.3 runs brightest to dimmest the wrong way", "245, 250, 244, 0, NULL", "245, 250, 0, 244, NULL"),
                           ("the touch reset is held by a command", "return level ? helper_send(chip, chip->commands->touch_on) : 0;",
                            "return helper_send(chip, chip->commands->touch_on);"),
                           ("a refused dark byte is taken as dark", "chip->lit = result ? chip->lit : false;", "chip->lit = false;"),
                           ("a lit light forgets its level", "return board_io_helper_dim(chip, level ? chip->level : 0);",
                            "return board_io_helper_dim(chip, level ? 100 : 0);"),
                           ("an absent helper is taken for present", "return chip->wire.present(chip->wire.context);", "return 0;")):
        check(map_mutant_caught(directory, old, new, golden), f"helper mutant not caught: {what}")
    check_expander_switch(directory, "STC8H1K28", "the helper", r"(?i)board_io_helper_\w+|stc8h1k28")


# Elecrow's bytes for the same steps (facts only; the repository carries no licence, so cited, not copied): CrowPanel Advance 7.0
# readme @52423c6b version notes 1.2 and 1.3, IDF Lesson03 main.c and Arduino lesson-03 BigInch_LVGL.ino of each version. Dark, then
# touch and full light as the examples send them; every backlight byte inside the readme's set, never the buzzer or speaker bytes
# (V1.2 0x15-0x18, V1.3 246-247).
HELPER_REFERENCE = {"V1.2": (0x05, [0x19, 0x10], set(range(0x05, 0x0A)) | {0x10}),
                    "V1.3": (245, [250, 0], set(range(0, 246)))}


def check_helper_reference(trace):
    """HW-161: the helper's bytes in the expander trace are the ones Elecrow's readme and examples send."""
    for revision, (dark, bring_up, backlight) in HELPER_REFERENCE.items():
        parts = trace.split(f"# STC8H1K28 {revision}:")
        if len(parts) < 2:
            check(False, f"the expander trace has no STC8H1K28 {revision} case")
            continue
        section = parts[1].split("\n# ")[0]
        writes = [int(byte, 16) for byte in re.findall(r"bare write ([0-9a-f]{2})", section)]
        levels = [int(byte, 16) for byte in re.findall(r" \d+:([0-9a-f]{2})", section)]
        check(writes[:3] == [dark] + bring_up, f"STC8H1K28 {revision} bring-up {writes[:3]} is not Elecrow's {[dark] + bring_up}")
        stray = sorted(set(writes[3:] + levels) - backlight)
        check(not stray, f"STC8H1K28 {revision} sends bytes outside Elecrow's backlight set: {stray}")


def map_mutant_caught(directory, old, new, golden):
    """True when the map test, built over board_io_expander_map.c with `old` turned into `new`, exits nonzero or leaves the golden trace."""
    mutant = Path(directory) / "mutant_expander_map"
    built = subprocess.run(["cc", "-std=gnu11", f"-I{COMPONENT / 'include'}", "-o", str(mutant), str(MAP_TEST),
                            str(mutated(directory, "board_io_expander_map.c", old, new))], capture_output=True, text=True)
    ran = subprocess.run([str(mutant)], capture_output=True, text=True) if built.returncode == 0 else None
    return ran is not None and (ran.returncode != 0 or ran.stdout != golden)


def check_expander_switch(directory, switch, label, pattern):
    """HW-161: with CONFIG_BOARD_IO_EXPANDER_<switch> off an ESP-IDF build of the expander sources links nothing matching `pattern`; on, it does."""
    for flags, want in (([], False), ([f"-DCONFIG_BOARD_IO_EXPANDER_{switch}=1"], True)):
        symbols = ""
        for source in ("board_io_expander.c", "board_io_expander_map.c", "board_io_select.c"):
            target = Path(directory) / ("expander_switch_" + source.replace(".c", ".o"))
            subprocess.run(["cc", "-c", "-std=gnu11", "-Wall", "-Werror", "-DESP_PLATFORM", f"-I{HERE / 'expander_stub'}",
                            f"-I{ROOT / 'probe/test/host/idf'}", f"-I{COMPONENT / 'include'}", *flags, "-o", str(target),
                            str(COMPONENT / source)], check=True)
            symbols += subprocess.run(["nm", str(target)], capture_output=True, text=True, check=True).stdout
            symbols += subprocess.run(["strings", str(target)], capture_output=True, text=True, check=True).stdout
        found = bool(re.search(pattern, symbols))
        check(found == want, f"the {switch} switch {'on' if want else 'off'} {'does not link' if want else 'still links'} {label}")


TCA95_TEST = HERE / "test_board_io_expander_tca95.c"
TCA95_LATCH_FIRST = """        uint32_t latch = 0;
        ESP_RETURN_ON_ERROR(expander->chip->read_output_reg(expander->chip, &latch), TAG, "latch");
        uint32_t wanted = level ? latch | mask : latch & ~mask;
        if (wanted != latch) {
            ESP_RETURN_ON_ERROR(expander->chip->write_output_reg(expander->chip, wanted), TAG, "latch");
        }
"""


def tca95_run(directory, name, expander_source):
    """test_board_io_expander_tca95.c against `expander_source`; its exit code."""
    program = Path(directory) / name
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{HERE / 'expander_stub'}", f"-I{ROOT / 'probe' / 'test' / 'host' / 'idf'}",
                    f"-I{COMPONENT / 'include'}", "-o", str(program), str(TCA95_TEST), str(expander_source),
                    str(COMPONENT / "board_io_expander_map.c")], check=True)
    return subprocess.run([str(program)], capture_output=True, text=True).returncode


def check_tca95_latch(directory):
    """HW-161: the TCA9535-map path writes a pin's level before its direction, the bytes of the reference drivers."""
    check(tca95_run(directory, "expander_tca95", COMPONENT / "board_io_expander.c") == 0,
          "the TCA9535-map writes differ from the reference or drive a pin high early")
    source = (COMPONENT / "board_io_expander.c").read_text()
    check(TCA95_LATCH_FIRST in source, "board_io_expander.c no longer holds the latch-first block the mutant removes")
    direction_first = mutated(directory, "board_io_expander.c", TCA95_LATCH_FIRST, "")
    check(tca95_run(directory, "mutant_expander_tca95", direction_first) != 0, "direction before level is not caught")


HOLDS_TEST = HERE / "test_board_io_expander_holds.c"
# From DS40583's power-on registers, each hold as level, output enable, direction: P0 high, P3 high, P5 low, P7 (CHG_EN) high.
TAB5_HOLD_WRITES = ["0x44 05=01", "0x44 07=fe", "0x44 03=01", "0x44 05=09", "0x44 07=f6", "0x44 03=09",
                    "0x44 07=d6", "0x44 03=29", "0x44 05=89", "0x44 07=56", "0x44 03=a9"]


def holds_build(directory, name, expander_source):
    """test_board_io_expander_holds.c linked with the lines module and `expander_source` as the driver."""
    program = Path(directory) / name
    sources = [HOLDS_TEST, expander_source] + [COMPONENT / source for source in (
        "board_io_expander_lines.c", "board_io_st7701.c", "board_io_power.c", "board_io_expander_map.c", "board_io_select.c")]
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{HERE / 'expander_stub'}", f"-I{ROOT / 'probe' / 'test' / 'host' / 'idf'}",
                    f"-I{COMPONENT / 'include'}", "-o", str(program), *map(str, sources)], check=True)
    return program


def holds_run(program, board, plain_text=None, charge_text=None, left=None):
    """The program over a board file's io_expander and expander_hold (`plain_text` and `charge_text` override what it states): its exit code and output lines."""
    import boardgen
    chip, address, sda, scl, pins, low = boardgen.expander_of(board)
    touch = board.get("touch") or {}
    arguments = [chip, address, sda, scl, *pins, low, boardgen.expander_pull_up(board["io_expander"]),
                 (touch.get("pins") or {}).get("int", -1), int(str(touch.get("addr", "0")), 16),
                 boardgen.expander_hold_text(board) if plain_text is None else plain_text,
                 boardgen.charge_hold_text(board) if charge_text is None else charge_text]
    environment = dict(os.environ, HOLDS_LEFT=left) if left else None   # the CH32V003's output register a warm restart left
    run = subprocess.run([str(program), *map(str, arguments)], capture_output=True, text=True, env=environment)
    return run.returncode, run.stdout.splitlines()


def check_tab5_holds(directory):
    """HW-67: the Tab5's holds write 0x44 bit-exact from power-on, P4 (PWROFF_PULSE) never an output and P0 never falling;
    a board file without CHG_EN, a hold on P4 and a driver that loses the other pins' bits each fail it. A line stored before chg=
    (P5 and P7 in exhold=) writes the same bytes, with chg= beside it or without."""
    board = yaml.safe_load((ROOT / "boards" / "m5stack-tab5.yml").read_text())
    program = holds_build(directory, "expander_holds", COMPONENT / "board_io_expander.c")
    code, writes = holds_run(program, board)
    check(code == 0 and writes == TAB5_HOLD_WRITES, f"the Tab5's 0x44 writes: exit {code}, {writes}")
    old_line, charge = "0x44:0:1,0x44:3:1,0x44:5:0,0x44:7:1", "0x44:7:1,0x44:5:0"
    check(holds_run(program, board, old_line, "") == (0, TAB5_HOLD_WRITES), "a line stored before chg= writes other bytes")
    check(holds_run(program, board, old_line, charge) == (0, TAB5_HOLD_WRITES), "a stored exhold= with chg= beside it writes other bytes")
    stale = holds_run(program, board, "0x44:0:1,0x44:3:1,0x44:5:1,0x44:7:0", charge)
    check(stale == (0, TAB5_HOLD_WRITES), f"chg= does not have the last word over a stored exhold= of the same pins: {stale}")
    without = dict(board, expander_hold=[hold for hold in board["expander_hold"] if hold["pin"] != 7])
    check(holds_run(program, without)[1] != TAB5_HOLD_WRITES, "a Tab5 without its CHG_EN hold is not caught")
    power_off = dict(board, expander_hold=board["expander_hold"][:3] + [{"addr": "0x44", "pin": 4, "level": "low"}])
    check(holds_run(program, power_off)[0] == 1, "a hold that turns 0x44 P4 (PWROFF_PULSE) to an output is not caught")
    overwrite = mutated(directory, "board_io_expander.c", "value = on ? expander->registers[index] | bit : expander->registers[index] & ~bit",
                        "value = on ? bit : 0")
    code, _ = holds_run(holds_build(directory, "mutant_expander_holds", overwrite), board)
    check(code == 1, "a driver that writes a pin's register without the others' bits is not caught")


# The ESP32-S3-Touch-LCD-7B (schematic, io_extension.h): TP_RST EXIO1, DISP EXIO2, LCD_RST EXIO3, USB_SEL EXIO5 low (USB), LCD_VDD_EN EXIO6.
CH32V003_BOARD = {"id": "ch32v003-fixture", "mcu": {"chip": "ESP32-S3"},
                "touch": {"controller": "GT911", "addr": "0x5D", "pins": {"sda": 8, "scl": 9, "int": 4, "rst": "none"}},
                "io_expander": {"chip": "CH32V003", "bus": "touch", "addr": "0x24", "backlight": 2, "lcd_reset": 3, "lcd_power": 6,
                                "touch_reset": 1},
                "expander_hold": [{"addr": "0x24", "pin": 5, "level": "low"}]}
# Open: every line low, then every line an output; power up, then both resets released (each low already, so not written again).
CH32V003_BOARD_WRITES = ["0x24 03=00", "0x24 02=ff", "0x24 03=40", "0x24 03=48", "0x24 03=4a"]


# The vendors' bytes for the same bring-up (facts only): waveshare/custom_io_expander_ch32v003 2.0.0 (Apache-2.0) reset() writes
# DIRECTION 0xFF and OUTPUT 0x00 as two [register, value] writes; ESP32-S3-Touch-LCD-7B examples/Arduino/examples/06_LCD/io_extension.cpp
# @c652c902 (Apache-2.0) IO_EXTENSION_Output writes [0x03, shadow] with the one bit changed. Power EXIO6, then release EXIO3 and EXIO1.
CH32V003_REFERENCE_OPEN = {"0x24 02=ff", "0x24 03=00"}


def ch32v003_reference_writes():
    """The output writes Waveshare's IO_EXTENSION_Output sends for the fixture's lines, from the registry driver's reset state."""
    shadow, writes = 0x00, []
    for pin in (6, 3, 1):
        shadow |= 1 << pin
        writes.append(f"0x24 03={shadow:02x}")
    return writes


def check_ch32v003_lines(directory):
    """HW-161: a CH32V003 with Waveshare's firmware is driven through its output register 0x03 after one open that writes every line low and
    then an output (0x02), cold and after a warm restart alike; one at an address that does not answer, and a driver that turns the lines to
    outputs before their levels, each fail."""
    program = holds_build(directory, "expander_holds", COMPONENT / "board_io_expander.c")
    cold = holds_run(program, CH32V003_BOARD)
    check(cold == (0, CH32V003_BOARD_WRITES), f"the 7B's CH32V003 writes: {cold}")
    check(set(cold[1][:2]) == CH32V003_REFERENCE_OPEN and cold[1][2:] == ch32v003_reference_writes(),
          f"the 7B's CH32V003 writes differ from the vendor drivers' bytes: {cold[1]}")
    check(holds_run(program, CH32V003_BOARD, left="0xff") == cold, "a warm restart's levels change what the CH32V003 is told")
    elsewhere = dict(CH32V003_BOARD, io_expander=dict(CH32V003_BOARD["io_expander"], addr="0x25"), expander_hold=[])
    check(holds_run(program, elsewhere)[0] == 1, "a CH32V003 that does not answer is driven anyway")
    order = mutated(directory, "board_io_expander.c", "register_write(expander, BOARD_IO_CH32V003_OUTPUT_REGISTER, 0x00), TAG",
                    "register_write(expander, BOARD_IO_CH32V003_DIRECTION_REGISTER, 0xFF), TAG")
    _, writes = holds_run(holds_build(directory, "mutant_ch32v003", order), CH32V003_BOARD)
    check(writes != CH32V003_BOARD_WRITES, "a CH32V003 open that skips the levels before the direction is not caught")


INIT_TEST = HERE / "test_board_io_expander_init.c"
# Seeed-Solution/SenseCAP_Indicator_ESP32 77edb8d2 lcd_panel_config.c lcd_panel_st7701s_init, as "cmd count delay bytes" lines.
SENSECAP_STEPS, SENSECAP_DIGEST = 38, "cd0733062a361f1d5bbf6568f216e62cdd25e9fccc21dc3ccdd45101d595be9c"
SENSECAP_LINES = ("4", "-1", "-1", "-1", "41", "48")   # expander IO0_4 for CS, GPIO41 SCK, GPIO48 SDA (Seeed's schematic)


def init_build(directory, name, mixed, lines_source=None):
    """test_board_io_expander_init.c with the lines module (or a mutated copy), with or without the mixed-bus switch."""
    program = Path(directory) / name
    sources = [INIT_TEST, lines_source or COMPONENT / "board_io_expander_lines.c"] + [COMPONENT / source for source in (
        "board_io_st7701.c", "board_io_power.c", "board_io_expander_map.c", "board_io_select.c")]
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", *(["-DCONFIG_BOARD_IO_ST7701_MIXED_BUS=1"] if mixed else []),
                    f"-I{HERE / 'expander_stub'}", f"-I{ROOT / 'probe' / 'test' / 'host' / 'idf'}", f"-I{COMPONENT / 'include'}",
                    "-o", str(program), *map(str, sources)], check=True)
    return program


def init_run(program, board, lines):
    """(exit code, the sequence's lines, the verdict line) of the program over one wiring."""
    run = subprocess.run([str(program), board, *lines], capture_output=True, text=True)
    output = run.stdout.splitlines()
    return run.returncode, output[:-1], output[-1] if output else ""


def check_mixed_init(directory):
    """HW-201: only the probe and the esp32s3-4mb class carry the switch; CS on the expander and SCK, SDA on GPIOs carry the
    same 9-bit words as a plain port, and release the GPIOs; Seeed's sequence is its vendor's; without the switch neither the
    mix nor the table is built; a line on neither, and a lines module that clocks SCK onto SDA's GPIO, are caught."""
    mixed = sorted(path.name for path in (ROOT / "panel").glob("sdkconfig*") if "CONFIG_BOARD_IO_ST7701_MIXED_BUS=y" in path.read_text().splitlines())
    check(mixed == ["sdkconfig.esp32s3-4mb"], f"the panel classes with the mixed ST7701 init bus are {mixed}, expected sdkconfig.esp32s3-4mb alone")   # @req HW-201
    check("# CONFIG_BOARD_IO_ST7701_MIXED_BUS is not set" in (ROOT / "panel/sdkconfig.defaults").read_text().splitlines(), "the panel leaves the mixed ST7701 init bus off by default")
    check("CONFIG_BOARD_IO_ST7701_MIXED_BUS=y" in (ROOT / "probe/sdkconfig.defaults").read_text().splitlines(), "the probe carries the mixed ST7701 init bus")
    import hashlib
    program = init_build(directory, "expander_init", True)
    code, steps, verdict = init_run(program, "seeed_sensecap_indicator_d1", SENSECAP_LINES)
    digest = hashlib.sha256("\n".join(steps).encode()).hexdigest()
    check(code == 0 and verdict.startswith("same "), f"the SenseCAP Indicator's mixed init bus: exit {code}, {verdict}")
    check(len(steps) == SENSECAP_STEPS and digest == SENSECAP_DIGEST,
          f"the SenseCAP Indicator's ST7701 table is Seeed's lcd_panel_st7701s_init: {len(steps)} steps, sha256 {digest}")
    code, _, verdict = init_run(program, "waveshare-esp32-s3-smart-86-box", ("0", "2", "1", "-1", "-1", "-1"))
    check(code == 0 and verdict.startswith("same "), f"an init bus all on the expander still clocks the same words: {verdict}")
    code, _, verdict = init_run(program, "seeed_sensecap_indicator_d1", ("4", "-1", "-1", "-1", "41", "-1"))
    check(code == 0 and verdict == "no port", f"an SDA on neither the expander nor a GPIO opens no port: {verdict}")
    plain = init_build(directory, "expander_init_plain", False)
    code, steps, verdict = init_run(plain, "seeed_sensecap_indicator_d1", SENSECAP_LINES)
    check(code == 0 and verdict == "no port" and len(steps) == 36,
          f"without CONFIG_BOARD_IO_ST7701_MIXED_BUS a mixed bus opens no port and the table is the Guition one: {verdict}, {len(steps)} steps")
    swapped = mutated(directory, "board_io_expander_lines.c", "gpio_set_level(s_wiring.init_gpio[which], level)",
                      "gpio_set_level(s_wiring.init_gpio[3 - which], level)")
    code, _, verdict = init_run(init_build(directory, "mutant_expander_init", True, swapped), "seeed_sensecap_indicator_d1", SENSECAP_LINES)
    check(code == 1, f"a lines module that drives the wrong GPIO is not caught: {verdict}")


POWER_TEST = COMPONENT / "test" / "test_board_io_power.c"


def power_run(directory, name, source):
    """test_board_io_power.c over `source` as board_io_power.c: its exit code, or None where it does not build."""
    program = Path(directory) / name
    built = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{COMPONENT / 'include'}", f"-I{COMPONENT}", "-o", str(program),
                            str(POWER_TEST), str(source)], capture_output=True, text=True)
    return subprocess.run([str(program)], capture_output=True, text=True).returncode if built.returncode == 0 else None


def check_charge_parser(directory):
    """HW-67: the chg= tests pass on board_io_power.c; a parser that takes any pin, a merge that lets exhold= win a pin, and one that
    drives a pin twice each fail them."""
    check(power_run(directory, "power", COMPONENT / "board_io_power.c") == 0, "test_board_io_power.c fails on board_io_power.c")
    for what, old, new in (("chg= takes any pin the syntax allows", "if (!charge_pin_allowed(board, allowed, &holds[hold])) {", "if (!charge_pin_allowed(board, allowed, &holds[hold]) && hold < 0) {"),
                           ("chg= takes any board's marked pin", "if (!strcmp(row->board, board) && row->address", "if (row->address"),
                           ("exhold= wins a pin both state", "merged[slot] = charge[hold];", "merged[slot] = slot == count ? charge[hold] : merged[slot];"),
                           ("a pin in both is driven twice", "count += slot == count;", "count++;")):
        mutant = mutated(directory, "board_io_power.c", old, new)
        check(power_run(directory, "mutant_power", mutant) not in (0, None), f"charge mutant not caught: {what}")


GATE_TEST = COMPONENT / "test" / "test_board_io_frame_gate.c"


def frame_gate_run(directory, name, source):
    """test_board_io_frame_gate.c built with `source` as the gate; its exit code and output, or None where it does not build."""
    program = Path(directory) / name
    built = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{COMPONENT}", f"-I{COMPONENT / 'include'}", "-o", str(program),
                            str(GATE_TEST), str(source)], capture_output=True, text=True)
    return subprocess.run([str(program)], capture_output=True, text=True) if built.returncode == 0 else None


def check_frame_gate(directory):
    """HW-182: a refresh's first copy starts only after a frame end later than its ask, the rest of the refresh does not wait,
    a timeout copies and is counted; each rule's mutant fails the scripted scan-out."""
    run = frame_gate_run(directory, "frame_gate", COMPONENT / "board_io_frame_gate.c")
    check(run is not None and run.returncode == 0, f"test_board_io_frame_gate: {run.stdout.strip() if run else 'does not build'}")
    for what, old, new in (("the arm is ignored", "if (!gate->next_copy_waits) {", "if (gate->next_copy_waits || 1) {"),
                           ("every flush waits", "if (!gate->inside_refresh) {", "if (1) {"),
                           ("a refresh's end is ignored", "gate->inside_refresh = !ends_refresh;", "gate->inside_refresh = ends_refresh || true;"),
                           ("the gate stays armed", "gate->next_copy_waits = false;", ""),
                           ("a stale signal opens it", "while (__atomic_load_n(&gate->frame_ends, __ATOMIC_ACQUIRE) == asked_at) {",
                            "if (__atomic_load_n(&gate->frame_ends, __ATOMIC_ACQUIRE) == asked_at) {"),
                           ("a frame end before the ask opens it", "uint32_t asked_at = __atomic_load_n(&gate->frame_ends, __ATOMIC_ACQUIRE);",
                            "uint32_t asked_at = __atomic_load_n(&gate->frame_ends, __ATOMIC_ACQUIRE) - 1;"),
                           ("a timeout is not counted", "gate->timeouts++;", "")):
        ran = frame_gate_run(directory, "mutant_frame_gate", mutated(directory, "board_io_frame_gate.c", old, new))
        check(ran is not None and ran.returncode != 0, f"frame gate mutant not caught: {what}")


RECOVERY_TEST = COMPONENT / "test" / "test_board_io_ppa_recovery.c"


def ppa_recovery_run(directory, name, source):
    """test_board_io_ppa_recovery.c built with `source` as the policy; its exit code and output, or None where it does not build."""
    program = Path(directory) / name
    built = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{COMPONENT}", f"-I{COMPONENT / 'include'}", "-o", str(program),
                            str(RECOVERY_TEST), str(source)], capture_output=True, text=True)
    return subprocess.run([str(program)], capture_output=True, text=True) if built.returncode == 0 else None


def check_ppa_recovery(directory):
    """HW-93: the PPA's retry waits double to a ceiling, a job that ends clears them, five failures in ten minutes latch; each rule's
    mutant fails the scripted failures."""
    run = ppa_recovery_run(directory, "ppa_recovery", COMPONENT / "board_io_ppa_recovery.c")
    check(run is not None and run.returncode == 0, f"test_board_io_ppa_recovery: {run.stdout.strip() if run else 'does not build'}")
    for what, old, new in (("the wait does not double", "recovery->backoff_ms * 2;", "recovery->backoff_ms;"),
                           ("the wait has no ceiling", "doubled > BOARD_IO_PPA_BACKOFF_CEILING_MS ?", "0 ?"),
                           ("the window is ignored", "now_us - oldest_us <= BOARD_IO_PPA_FAILURE_WINDOW_US", "1"),
                           ("the first failure latches", "if (oldest_us && now_us", "if (now_us"),
                           ("a job's end keeps the wait", "recovery->backoff_ms = 0;", ""),
                           ("every end is a recovery", "recovery->on_trial = false;", ""),
                           ("a latched PPA is retried", "return recovery->dead || (", "return ("),
                           ("the wait is not kept", "now_us < recovery->retry_us", "now_us < 0")):
        ran = ppa_recovery_run(directory, "mutant_ppa_recovery", mutated(directory, "board_io_ppa_recovery.c", old, new))
        check(ran is not None and ran.returncode != 0, f"ppa recovery mutant not caught: {what}")


COPROCESSOR_TEST = COMPONENT / "test" / "test_board_io_coprocessor.c"


def coprocessor_run(directory, name, source, test=COPROCESSOR_TEST):
    """`test` built with `source` as the code under test; its run, or None where it does not build."""
    program = Path(directory) / name
    built = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-I{COMPONENT / 'include'}", "-o", str(program),
                            str(test), str(source)], capture_output=True, text=True)
    return subprocess.run([str(program)], capture_output=True, text=True) if built.returncode == 0 else None


def check_coprocessor(directory):
    """HW-215: the COBS codec against the published vectors, every split of a stream, bad and overlong frames, the packets;
    each rule's mutant fails it."""
    run = coprocessor_run(directory, "coprocessor", COMPONENT / "board_io_coprocessor.c")
    check(run is not None and run.returncode == 0, f"test_board_io_coprocessor: {run.stdout.strip() if run else 'does not build'}")
    for what, old, new in (("a block never closes at 254", "if (!packet[index] || code == 0xFF) {", "if (!packet[index]) {"),
                           ("the closing zero is left off", "    frame[out++] = 0;\n    return out;", "    return out;"),
                           ("a zero inside a block is taken", "if (!frame[in] || out == room) {", "if (out == room) {"),
                           ("a block past the end is read", "if (!code || in + code - 1 > length) {", "if (!code) {"),
                           ("a full block adds a zero", "if (code != 0xFF && in < length) {", "if (in < length) {"),
                           ("an overlong frame is cut short", "if (reader->filled < sizeof reader->frame) {", "if (reader->filled < sizeof reader->frame - 2) {"),
                           ("a frame stays after its zero", "        reader->filled = 0;\n", ""),
                           ("a bad frame is not counted", "reader->dropped++;", ""),
                           ("a short reading is read", "if (length < 1 + sizeof *value ||", "if (length < 1 ||"),
                           ("a 0xBx command is a reading", "packet[0] > BOARD_IO_COPROCESSOR_VOC_INDEX", "packet[0] > 0xBF")):
        ran = coprocessor_run(directory, "mutant_coprocessor", mutated(directory, "board_io_coprocessor.c", old, new))
        check(ran is not None and ran.returncode != 0, f"coprocessor mutant not caught: {what}")


AT_MODEM_TEST = COMPONENT / "test" / "test_board_io_at_modem.c"


def check_at_modem(directory):
    """HW-273: quoting, the join and baud lines, the line reader and the reply parsers; each rule's mutant fails it."""
    run = coprocessor_run(directory, "at_modem", COMPONENT / "board_io_at_modem.c", AT_MODEM_TEST)
    check(run is not None and run.returncode == 0, f"test_board_io_at_modem: {run.stdout.strip() if run else 'does not build'}")
    for what, old, new in (("a comma is not escaped", "*text == '\\\\' || *text == '\"' || *text == ','", "*text == '\\\\' || *text == '\"'"),
                           ("the closing quote's room is not kept", "if (length + escaped + 1 + 2 > room) {", "if (length + escaped + 1 + 1 > room) {"),
                           ("a 33-byte SSID is taken", "ssid_length > BOARD_IO_AT_SSID_MAX ||", "ssid_length > BOARD_IO_AT_SSID_MAX + 1 ||"),
                           ("a 65-byte password is taken", "strlen(password) > BOARD_IO_AT_PASSWORD_MAX ||", ""),
                           ("the \\r stays on a line", "reader->filled--;", ""),
                           ("an overlong line is delivered cut", "if (reader->overlong) {\n            reader->dropped++;\n        } else if", "if"),
                           ("busy is another line", "if (!strncmp(line, \"busy \", 5)) {", "if (!strncmp(line, \"busy! \", 6)) {"),
                           ("an SSID ends at its first quote and comma", "            strncmp(end + 2 + 17, \"\\\",\", 2)) {\n            continue;", "            strncmp(end + 2 + 17, \"\\\",\", 2)) {\n            return false;"),
                           ("a 33-byte scanned SSID is taken", "end == channel_text || ssid_length > BOARD_IO_AT_SSID_MAX", "end == channel_text"),
                           ("a BSSID's colons are not read", "(byte_index < 5 && pair[2] != ':')", "(byte_index < 5 && !pair[2])"),
                           ("a join code with a tail is read", "end != line + sizeof prefix - 1 && !*end &&", "end != line + sizeof prefix - 1 &&"),
                           ("a MAC's tail is not read", "&& !strcmp(text + 17, \"\\\"\")", "&& !strncmp(text + 17, \"\\\"\", 1)")):
        ran = coprocessor_run(directory, "mutant_at_modem", mutated(directory, "board_io_at_modem.c", old, new), AT_MODEM_TEST)
        check(ran is not None and ran.returncode != 0, f"at modem mutant not caught: {what}")


TOUCH_SPI_TEST = COMPONENT / "test" / "test_board_io_touch_spi.c"


def touch_spi_run(directory, name, source, hosts=3):
    """test_board_io_touch_spi.c over `source` on a chip with `hosts` SPI hosts, or None where it does not build."""
    program = Path(directory) / name
    built = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-DESP_PLATFORM", "-DCONFIG_BOARD_IO_TOUCH_SPI=1",
                            f"-DSOC_SPI_PERIPH_NUM={hosts}", f"-I{ROOT / 'probe/test/host/idf'}", f"-I{COMPONENT / 'include'}",
                            "-o", str(program), str(TOUCH_SPI_TEST), str(source)], capture_output=True, text=True)
    return subprocess.run([str(program)], capture_output=True, text=True) if built.returncode == 0 else built


def check_touch_spi(directory):
    """HW-40: a touch chip's own SPI bus, on a chip with three SPI hosts and on one with two; each rule's mutant fails it."""
    source = COMPONENT / "board_io_touch_spi.c"
    for hosts in (3, 2):
        run = touch_spi_run(directory, f"touch_spi_{hosts}", source, hosts)
        check(run.returncode == 0, f"test_board_io_touch_spi, {hosts} hosts: {run.stdout.strip()} {run.stderr.strip()}")
    for what, old, new in (("the device goes on the display's host", "(esp_lcd_spi_bus_handle_t) host, &io_config", "(esp_lcd_spi_bus_handle_t) SPI2_HOST, &io_config"),
                           ("data in and out are swapped", ".mosi_io_num = own_bus->data_out, .miso_io_num = own_bus->data_in", ".mosi_io_num = own_bus->data_in, .miso_io_num = own_bus->data_out"),
                           ("the bus takes a DMA channel", "&pins, SPI_DMA_DISABLED", "&pins, SPI_DMA_CH_AUTO"),
                           ("a failure leaves the bus open", "        spi_bus_free(host);\n", ""),
                           ("a failure frees the display's bus", "if (error != ESP_OK && config->own_bus) {", "if (error != ESP_OK) {")):
        ran = touch_spi_run(directory, "mutant_touch_spi", mutated(directory, "board_io_touch_spi.c", old, new))
        check(ran.returncode != 0 and "FAIL" in ran.stdout, f"touch spi mutant not caught: {what}: {ran.stderr[:200]}")


DSI_TEST = COMPONENT / "test" / "test_board_io_dsi.c"
# What board_io_dsi.c includes from ESP-IDF, each written as one include of dsi_stub/fake_dsi_idf.h.
DSI_IDF_HEADERS = ["soc/soc_caps.h", "driver/ppa.h", "freertos/FreeRTOS.h", "freertos/semphr.h", "freertos/task.h"] + [
    f"{name}.h" for name in ("esp_attr", "esp_cache", "esp_check", "esp_err", "esp_lcd_ek79007", "esp_lcd_ili9881c", "esp_lcd_jd9165",
                             "esp_lcd_jd9365", "esp_lcd_mipi_dsi", "esp_lcd_panel_io", "esp_lcd_panel_ops", "esp_lcd_st7121",
                             "esp_lcd_st7123", "esp_lcd_st7701", "esp_lcd_st7703", "esp_ldo_regulator", "esp_log", "esp_rom_sys",
                             "esp_timer", "nvs", "ppa_priv")]


def dsi_copy_run(directory, name, source):
    """test_board_io_dsi.c built with `source` as the DSI backend; (the finished run, the compiler's complaint)."""
    headers = Path(directory) / "dsi_headers"
    for header in DSI_IDF_HEADERS:
        (headers / header).parent.mkdir(parents=True, exist_ok=True)
        (headers / header).write_text('#include "fake_dsi_idf.h"\n')
    program = Path(directory) / name
    built = subprocess.run(["cc", "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", f"-I{headers}",
                            f"-I{COMPONENT / 'test' / 'dsi_stub'}", f"-I{COMPONENT / 'include'}", f"-I{COMPONENT}", "-o", str(program),
                            str(DSI_TEST), str(source), str(COMPONENT / "board_io_orient.c"), str(COMPONENT / "board_io_ppa_recovery.c"),
                            str(COMPONENT / "board_io_frame_gate.c")], capture_output=True, text=True)
    if built.returncode:
        return None, built.stderr
    return subprocess.run([str(program)], capture_output=True, text=True, timeout=120), ""


def check_dsi_copy(directory):
    """HW-93, HW-95: every draw of the DSI copy hook reports done once, with its pixels, while the PPA loses, delays and refuses jobs."""
    run, complaint = dsi_copy_run(directory, "dsi_copy", COMPONENT / "board_io_dsi.c")
    check(run is not None and run.returncode == 0, f"test_board_io_dsi: {run.stdout.strip() if run else complaint.strip()[:3000]}")
    for what, old, new in (("a draw does not wait for the area before it", "xSemaphoreTake(s_area_free, portMAX_DELAY);", ""),
                           ("the timeout reads the next draw's source", "const uint16_t *source = (const uint16_t *) hook->src_data + s_area.offset;",
                            "const uint16_t *source = (const uint16_t *) hook->src_data + s_block_offset;"),
                           ("strips have no timeout", "if (queued) {\n        job_watch();", "if (queued) {"),
                           ("an area has no timeout", "if (result == ESP_OK) {\n        job_watch();", "if (result == ESP_OK) {"),
                           ("a copy skips the PPA", "if (s_turner && !ppa_paused()) {", "if (0) {"),
                           ("the hung job is not dropped before the next area", "if (!s_turner || !ppa_reset()) {", "if (!s_turner || !(1 || ppa_reset())) {")):
        ran, complaint = dsi_copy_run(directory, "mutant_dsi_copy", mutated(directory, "board_io_dsi.c", old, new))
        check(ran is not None and ran.returncode != 0, f"dsi copy mutant not caught: {what} {complaint.strip()[:600]}")


def check_expander(program):
    """HW-67: chip names, and one io_expander block read the same by boardnvs (NVS) and mksite (setup line)."""
    for chip, want in {"CH422G": "ch422g", "TCA9554": "tca9554", "PCA9554A": "tca9554", "XL9535": "xl9535",
                       "PI4IOE5V6408": "pi4ioe5v6408", "": "none", "PCA9557": "tca9554", "AW9523": "aw9523", "XL9555": "xl9535",
                       "PCF8574": "pcf8574", "PCF8574A": "pcf8574", "CH32V003": "ch32v003", "CH32V006": "refused", "MCP23017": "mcp23017",
                       "M5IOE1": "m5ioe1", "M5PM1": "m5pm1", "PCAL6416A": "xl9535", "TCA6416A": "xl9535",
                       "STC8H1K28-V1.2": "stc8h1k28_v12", "STC8H1K28-V1.3": "stc8h1k28_v13", "STC8H1K28": "refused"}.items():
        got = subprocess.run([str(program), "expander", chip or " "], capture_output=True, text=True,
                             check=True).stdout.strip()
        check(got == want, f"expander {chip!r} is {got}, expected {want}")
    layouts = table_rows("board_io_expander_map.c", "LAYOUTS", r'\{"(\w+)", BOARD_IO_EXPANDER_(\w+)')
    for chip, kind in layouts:
        got = subprocess.run([str(program), "expander", chip], capture_output=True, text=True, check=True).stdout.strip()
        check(got == kind.lower(), f"the probe's layout {chip} is kind {kind}, the chip table reads it as {got}")
    drivers = table_rows("board_io_expander.c", "EXPANDER_DRIVERS", r"\{BOARD_IO_EXPANDER_(\w+),")
    bare = table_rows("board_io_expander.c", "EXPANDER_DRIVERS", r"\{BOARD_IO_EXPANDER_(\w+), (?:pcf8574|ch32v003|helper)_open,")   # no layout: the probe never switches one
    check(sorted([kind for _, kind in layouts] + bare) == sorted(drivers), f"register layouts {layouts} and the unswitched {bare} against the drivers {drivers}")
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    import boardsite
    import boardnvs
    # The Waveshare ESP32-S3-Touch-LCD-4.3's wiring (Espressif's board header): TP_RST IO1, LCD_RST IO3, BL IO2, INT 4.
    board = {"id": "expander-fixture", "mcu": {"chip": "ESP32-S3"},
             "touch": {"controller": "GT911", "addr": "0x5D", "pins": {"sda": 8, "scl": 9, "int": 4, "rst": "none"}},
             "io_expander": {"chip": "CH422G", "bus": "touch", "addr": "0x24", "backlight": 2, "lcd_reset": 3,
                             "touch_reset": 1}}
    check(boardgen.expander_of(board) == ("CH422G", 0x24, 8, 9, [2, 3, -1, 1, -1, -1, -1], 0b1010),
          f"both resets are active low by default; boardgen reads {boardgen.expander_of(board)}")
    flat_touch = {"sda": 8, "scl": 9, "int": 4, "rst": "none", "controller": "GT911", "addr": "0x5D"}   # mksite flattens
    line = boardsite.expander_setup(board, flat_touch)
    check(line == ["exp=CH422G", "expa=36", "expbus=8,9", "expio=2,3,-1,1,-1,-1,-1", "explow=10", "tirq=4", "tadr=93"],
          f"mksite writes {line}")
    check(boardnvs.gt911_rows(board["touch"], board["touch"]["pins"], board) == [("tirq", "i32", 4), ("tadr", "i32", 0x5D)],
          "boardnvs carries a GT911's INT beside an expander touch reset")
    high = dict(board, io_expander=dict(board["io_expander"], active_high=["touch_reset"], active_low=["backlight"]))
    check(boardgen.expander_of(high)[5] == 0b0011, f"active_high and active_low turn a role: {boardgen.expander_of(high)}")
    check(boardsite.expander_setup(high, flat_touch)[4] == "explow=3", "mksite applies the same rule")
    for bad in ({"active_low": ["lcd_reset"], "active_high": ["lcd_reset"]}, {"active_low": ["reset"]}):
        try:
            boardgen.expander_of(dict(board, io_expander=dict(board["io_expander"], **bad)))
            check(False, f"io_expander {bad} is ambiguous and must be refused")
        except SystemExit:
            pass


def check_wall_panel_line():
    """HW-1: no board is compiled in, so the Waveshare 7B's page line carries its link, its SDIO pins and its mounting."""
    import boardsite
    line = boardsite.board_setup(boardsite.read_board(ROOT / "boards" / "waveshare-p4-7b.yml"), unverified_ok=True) or ""
    words = ("bus=dsi", "dsi=2,1000,3,2500", "sdio=18,19,14,15,16,17,54", "rotm=180")
    check(all(f" {word} " in f" {line} " for word in words), f"the Waveshare 7B has a setup line: {line}")


def check_new_board_files():
    """HW-67, HW-88, HW-89: the Tab5's and the Smart 86 Box's files, read alike by boardnvs (NVS) and boardsite."""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardnvs
    import boardsite
    tab5_path, box_path = ROOT / "boards" / "m5stack-tab5.yml", ROOT / "boards" / "waveshare-esp32-s3-smart-86-box.yml"
    nvs = {key: value for key, _, value in boardnvs.rows(yaml.safe_load(tab5_path.read_text()))}
    check((nvs["exp"], nvs["expa"], nvs["x1"], nvs["x3"], nvs["exup"], nvs["exhold"], nvs["chg"]) == ("PI4IOE5V6408", 0x43, 4, 5, 2, "0x44:0:1,0x44:3:1", "0x44:5:0,0x44:7:1"),
          f"boardnvs: the Tab5's expander, its pull-up release, the 0x44 holds and its charger switches, got {nvs}")
    check([nvs[f"sdio{line}"] for line in range(7)] == [12, 13, 11, 10, 9, 8, 15] and nvs["bus"] == 4 and nvs["dmbps"] == 1000,
          f"boardnvs: the Tab5's SDIO pins and DSI link, got {nvs}")
    line = boardsite.board_setup(boardsite.read_board(tab5_path), unverified_ok=True) or ""
    for word in ("bus=dsi", "dsi=2,1000,3,2500", "rgb=70000000,2,40,40,2,8,220,0", "exp=PI4IOE5V6408", "expa=67",
                 "expio=-1,4,-1,5,-1,-1,-1", "expup=2", "exhold=0x44:0:1,0x44:3:1", "chg=0x44:5:0,0x44:7:1", "sdio=12,13,11,10,9,8,15", "tctrl=ST7123"):
        check(f" {word}" in f" {line} ", f"mksite: the Tab5's line lacks {word}: {line}")
    check_wall_panel_line()
    box_nvs = {key: value for key, _, value in boardnvs.rows(yaml.safe_load(box_path.read_text()))}
    check([box_nvs[f"x{role}"] for role in range(7)] == [-1, 7, -1, 5, 0, 2, 1] and box_nvs["ics"] == -1 and box_nvs["bl_low"] == 1,
          f"boardnvs: the Smart 86 Box's expander roles and init bus, got {box_nvs}")
    box_line = boardsite.board_setup(boardsite.read_board(box_path), unverified_ok=True) or ""
    check(" expio=-1,7,-1,5,0,2,1 " in f" {box_line} " and " ispi=" not in box_line and " bl_low=1 " in f" {box_line} ",
          f"mksite: the Smart 86 Box's line carries its init bus as expander roles: {box_line}")


def check_new_board_refusals():
    """HW-67: a pull-up release on a chip without one, or naming no role, and a malformed hold are refused."""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    for bad in ({"chip": "TCA9554", "pull_up_release": ["lcd_reset"]}, {"chip": "PI4IOE5V6408", "pull_up_release": ["reset"]}):
        try:
            boardgen.expander_pull_up(bad)
            check(False, f"pull_up_release {bad} must be refused")
        except SystemExit:
            pass
    for bad in ([{"addr": "0x44", "pin": 16, "level": "high"}], [{"addr": "0x44", "pin": 0, "level": "on"}],
                [{"addr": "68", "pin": 0, "level": "high"}], [{"addr": "0xg4", "pin": 0, "level": "high"}],
                [{"addr": "0x44", "pin": 0, "level": "high"}] * 2, [{"addr": "0x44", "pin": 7, "level": "high", "charge": "yes"}],
                [{"addr": "0x44", "pin": 7, "level": "high", "charge": True}, {"addr": "0x44", "pin": 7, "level": "low"}],
                [{"addr": "0x44", "pin": pin, "level": "high", "charge": True} for pin in range(5)]):
        try:
            boardgen.expander_hold_text({"id": "bad", "io_expander": {"chip": "PI4IOE5V6408"}, "expander_hold": bad})
            check(False, f"expander_hold {bad} must be refused")
        except SystemExit:
            pass


def check_tab5_revisions(program):
    """HW-90: the PI4IOE5V6408 identity, and the Tab5's revisions as esp-bsp's bsp_get_board_version() tells them
    apart (0x55 first, then 0x14), held to the board file's list."""
    for id_byte, want in ((0xA2, "1"), (0xA0, "1"), (0xA3, "1"), (0xE2, "0"), (0x00, "0"), (0xA4, "0")):   # DS40583 table 3
        check(run(program, "pi4ioe", id_byte) == [want], f"PI4IOE5V6408 id 0x{id_byte:02x} is {want}")
    answers = {"st7123": ("0x55", "3"), "st7121": ("0x55", "1"), "ili9881c": ("0x14", "-1")}
    for bus, want in ((answers["st7123"], "ST7123"), (answers["st7121"], "ST7121"), (answers["ili9881c"], "ILI9881C"),
                      (("0x55", "2"), "none"), (("0x5D", "-1"), "none"), (("0x55", "3", "0x14", "-1"), "ST7123")):
        check(run(program, "revision", "m5stack-tab5", *bus)[:1] == [want], f"Tab5 with {bus} picks {want}")
    check(run(program, "revision", "m5stack-tab5", "0x14", "-1")[1:] == ["GT911", "20", "23", "1000", "60000000", "40", "140",
                                                                          "40", "4", "20", "20"], "the GT911 panel's touch, held INT and timing")
    check(run(program, "revision", "waveshare-p4-7b", "0x14", "-1") == ["no", "table"], "a board whose panel never changed has none")
    tab5 = yaml.safe_load((ROOT / "boards" / "m5stack-tab5.yml").read_text())
    for revision in tab5["revisions"]:
        check(run(program, "revision", "m5stack-tab5", *answers[revision["id"]])[:1] == [revision["controller"]],
              f"the board file's revision {revision['id']} is the table's")


def check_vendor_tables(program):
    """HW-90, HW-89: the transcribed init sequences held to sha256 digests of the upstream tables, as
    "cmd count delay bytes" lines."""
    import hashlib
    digests = {("override", "m5stack-tab5", "ILI9881C"): (195, "4d109989c1dfc1819b1714e7e0dc5a64b6a2116680d32e4a4e847b84b80f564d"),
               # upstream's 0xA3 and 0xE8 counts cut to the bytes it lists (board_io_init.c says why)
               ("override", "m5stack-tab5", "ST7123"): (27, "005f93228408672a1206cbc6e81506cc1d319f37f00119265d1ae27ebcc3f1b5")}
    for words, (steps, digest) in digests.items():
        lines = subprocess.run([str(program), *words], capture_output=True, text=True, check=True).stdout.splitlines()
        got = hashlib.sha256("\n".join(lines).encode()).hexdigest()
        check(len(lines) == steps and got == digest, f"{words}: {len(lines)} steps, sha256 {got}; esp-bsp's has {steps}, {digest}")
    box_steps = subprocess.run([str(program), "st7701", "waveshare-esp32-s3-smart-86-box"], capture_output=True, text=True,
                               check=True).stdout.splitlines()
    # esp_lcd_st7701's own three, then the BSP's lcd_init_cmds (35 commands).
    check(box_steps[:3] == ["ff 5 0 77 01 00 00 00", "36 1 0 00", "3a 1 0 60"], f"the driver's own three first: {box_steps[:3]}")
    got = hashlib.sha256("\n".join(box_steps[3:]).encode()).hexdigest()
    check(len(box_steps) == 38 and got == "b938c58a5bf710c2cb1823e6cec172a92e7c655f018f7f74b6db22ace8387c55",
          f"the Smart 86 Box's ST7701 table is Waveshare's lcd_init_cmds: {len(box_steps)} steps, sha256 {got}")


def check_panel_ids(program):
    """HW-90: the Waveshare P4-86 panel's glass told apart as Waveshare's lcd_panel_probe.c does (DCS 0x04 38 21 1F, else the
    JD9365's page 1 then 0x8D 0x8E 93 65), each glass's init held to a digest of its vendor table, and an image class that
    carries a listed board keeps the ID read."""
    import hashlib
    board = "waveshare_esp32_p4_86_panel"
    for answers, want in ((["38211f"], "ST7703 1 0 0"), (["000000", "93", "65"], "JD9365 3 5 0"),
                          (["000000", "93", "64"], "none 3 5 0"), (["fail"], "none 0 0 1"), (["000000", "fail"], "none 1 5 1"),
                          (["38211e", "93", "65"], "JD9365 3 5 0")):
        got = " ".join(run(program, "panelid", board, *answers))
        check(got == want, f"{board} answering {answers} gives {got!r}, not {want!r}")
    check(run(program, "panelid", "m5stack-tab5") == ["no-table", "0", "0", "0"], "a board with one glass has no table")
    # Digests of the vendor tables as "cmd count delay bytes" lines, read out of the pinned sources by a script, not typed:
    # waveshare/esp_lcd_st7703 2.0.0 esp_lcd_st7703.c 132-180 and waveshare/waveshare_boards 0.3.9 jd9365_720_720_init.h 8-239.
    for controller, steps, digest, timing in (
            ("ST7703", 24, "71ad5b21a2c62ca58874196afe9687c073121161d8133a5b9ebb14615ae44080", "timing 0 0 0 0 0 0 0"),
            ("JD9365", 210, "11d962cc31e9186dc91d5af0356ada8eb5543f7f57ecb8edad8850f9c8516db9", "timing 34285714 24 30 30 2 16 12")):
        lines = subprocess.run([str(program), "panelinit", board, controller], capture_output=True, text=True,
                               check=True).stdout.splitlines()
        got = hashlib.sha256("\n".join(lines[:-1]).encode()).hexdigest()
        check(len(lines) - 1 == steps and got == digest, f"{controller}: {len(lines) - 1} steps, sha256 {got}; Waveshare's has {steps}, {digest}")
        check(lines[-1:] == [timing], f"{controller}'s timing is {lines[-1:]}, not {timing}")
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    source = (COMPONENT / "board_io_panel_id.c").read_text()
    listed = re.findall(r'^    \{"([a-z0-9-]+)", [A-Z0-9_]+, \(int\)', source, re.M)
    check(listed == ["waveshare-esp32-p4-86-panel"], f"board_io_panel_id.c lists {listed}")
    for ident in listed:
        entry = yaml.safe_load((ROOT / "boards" / "reference" / "boards" / f"{ident.replace('-', '_')}.yaml").read_text())
        image = boardgen.image_class({"mcu": {"chip": entry.get("mcu"), "flash_mb": (entry.get("module") or {}).get("flash_mb")}})
        fragment = ROOT / "panel" / f"sdkconfig.defaults.{image}"
        check(fragment.is_file() and "CONFIG_BOARD_IO_DSI_PANEL_ID=y" in fragment.read_text().splitlines(),
              f"{ident}: its image class {image} does not set CONFIG_BOARD_IO_DSI_PANEL_ID=y")


def check_sleep_display_off(program):
    """HW-176: the boards whose file states panel.sleep_display_off are the boards board_io_st7701 blanks in sleep."""
    stated, coded = set(), set()
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text())
        if (board.get("panel") or {}).get("sleep_display_off"):
            stated.add(board["id"])
        if subprocess.run([str(program), "st7701-blank", board["id"]], capture_output=True, text=True,
                          check=True).stdout.strip() == "28":
            coded.add(board["id"])
    check(stated == coded == {"waveshare-esp32-s3-smart-86-box"}, f"sleep_display_off: files {stated}, table {coded}")


def check_power():
    """HW-83: a board file's power_enable read the same by boardgen, boardnvs (NVS) and mksite (setup line)."""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    import boardnvs
    import boardsite
    board = boardsite.read_board_text("id: power-fixture\npower_enable:\n  - {gpio: 15, level: high}\n  - {gpio: 16, level: low}\n")
    check(boardgen.power_enable_text(board) == "15:1,16:0", f"the small reader and boardgen read {board}")
    fixture = (ROOT / "boards" / "dlc35010r.yml").read_text() + "\npower_enable:\n  - {gpio: 17, level: high}\n"
    line = boardsite.board_setup(boardsite.read_board_text(fixture), unverified_ok=True) or ""
    check(line.endswith(" pwr=17:1"), f"mksite ends the line with pwr=: {line}")
    rows = boardnvs.rows(dict(boardgen.yaml.safe_load(fixture)))
    check(("pwr", "string", "17:1") in rows, "boardnvs writes the NVS row pwr")
    check(not [row for row in boardnvs.rows(boardgen.yaml.safe_load((ROOT / "boards" / "dlc35010r.yml").read_text()))
               if row[0] == "pwr"], "a board without power_enable writes no pwr")
    for bad in ([{"gpio": 15}], [{"gpio": 49, "level": "high"}], [{"gpio": 15, "level": "high"}] * 2,
                [{"gpio": gpio, "level": "low"} for gpio in range(5)], [{"pin": 15, "level": "high"}]):
        try:
            boardgen.power_enable_text({"id": "bad", "power_enable": bad})
            check(False, f"power_enable {bad} must be refused")
        except SystemExit:
            pass


def check_dsi(program):
    """HW-69: which families speak DSI, and the init overrides held to what their boards measured."""
    capable = dict(line.split() for line in
                   subprocess.run([str(program), "dsi"], capture_output=True, text=True, check=True).stdout.splitlines())
    want = {"ek79007", "jd9365", "jd9165", "ili9881c", "st7703", "st7123", "st7121", "st7701"}
    check({name for name, on in capable.items() if on == "1"} == want, f"DSI families {capable}")
    steps = subprocess.run([str(program), "override", "waveshare-p4-7b", "EK79007"], capture_output=True, text=True,
                           check=True).stdout.splitlines()
    check(steps == [f"{register:02x} 1 0 88" for register in range(0x80, 0x87)] + ["11 0 120"],
          f"waveshare-p4-7b's EK79007 override is the measured flat gamma then sleep-out: {steps}")
    d1001 = subprocess.run([str(program), "override", "seeed-reterminal-d1001", "JD9365"], capture_output=True,
                           text=True, check=True).stdout.splitlines()
    check(d1001 == ["11 1 500 00", "e0 1 0 00", "e1 1 0 93", "e2 1 0 65", "e3 1 0 f8", "80 1 0 01", "e0 1 0 00",
                    "29 1 50 00"], f"the reTerminal D1001's JD9365 override is Seeed's short sequence: {d1001}")
    none = subprocess.run([str(program), "override", "waveshare-p4-7b", "JD9365"], capture_output=True, text=True,
                          check=True).stdout
    check(none == "", "an override applies to its own controller only")
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text()) or {}
        panel = board.get("panel") or {}
        if board.get("id") and panel.get("interface") == "mipi_dsi":
            family = classify(program, [str(panel.get("controller"))])[str(panel.get("controller"))][0]
            check(capable.get(family) == "1", f"{board['id']}: {family} is not a DSI family")


def listed_boards():
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text()) or {}
        if board.get("id"):
            yield board


def check_listed(program, boards):
    """Every listed board's panel and touch controller, and the spellings tables; the families, by name."""
    check({b["id"] for b in boards} == set(LISTED_PANEL), "every listed board has an expected panel family")
    names = [str((b.get("panel") or {}).get("controller", "")) for b in boards]
    names += [str((b.get("touch") or {}).get("controller", "")) for b in boards]
    names += list(SPELLINGS) + list(TOUCH_SPELLINGS)
    families = classify(program, names)
    for board in boards:
        panel = str((board.get("panel") or {}).get("controller", ""))
        check(families[panel][0] == LISTED_PANEL.get(board["id"]),
              f"{board['id']}: {panel!r} is {families[panel][0]}, expected {LISTED_PANEL.get(board['id'])}")
        touch = (board.get("touch") or {}).get("controller")
        if touch:
            check(families[str(touch)][1] == LISTED_TOUCH.get(board["id"]),
                  f"{board['id']}: touch {touch!r} is {families[str(touch)][1]}")
    for spelling, family in TOUCH_SPELLINGS.items():
        check(families[spelling][1] == family, f"touch {spelling!r} is {families[spelling][1]}, expected {family}")
    for spelling, family in SPELLINGS.items():
        check(families[spelling][0] == family, f"{spelling!r} is {families[spelling][0]}, expected {family}")
    return families


def check_corpus(program):
    """Every corpus entry classified, the counts printed; the corpus, for the checks after."""
    sys.path.insert(0, str(ROOT / "tools" / "harvest_boards"))
    import store
    corpus = store.load_corpus(ROOT / "boards" / "reference")["boards"]
    controllers = [str((entry.get("panel") or {}).get("controller") or "") for entry in corpus]
    corpus_families = classify(program, controllers)
    counts = {}
    for name in controllers:
        counts[corpus_families[name][0]] = counts.get(corpus_families[name][0], 0) + 1
    print("corpus panel families:", ", ".join(f"{k} {v}" for k, v in sorted(counts.items(), key=lambda kv: -kv[1])))
    return corpus


EPAPER = re.compile(r"^(?:IL38|IT89|GDE|UC81|JD79|SSD16[78]|EPD)", re.I)


def is_epaper(entry):
    """An e-paper panel (a busy line, or an e-paper controller's name) never takes an LCD driver."""
    return "busy" in (entry.get("pins") or {}) or bool(EPAPER.match(str((entry.get("panel") or {}).get("controller") or "")))


def check_none_refused(choices, lcd, lcd_names):
    for entry, name in zip(lcd, lcd_names):
        check(choices[name][0] != "refused" or name in UNDRIVEN, f"corpus {entry['id']}: {name!r} would be refused")


def check_choice(program, boards, families, corpus):
    """HW-65: no SPI/i80 corpus entry refused, listed boards on their own driver, a name nobody uses refused."""
    carried = panel_carried()
    check({"ili9341", "st7789", "st7796", "axs15231b", "sh8601", "co5300", "st7735", "ssd1683", "uc8179"} <= set(carried),
          f"the panel carries {carried}")
    lcd = [entry for entry in corpus if (entry.get("panel") or {}).get("bus") in ("spi", "i80") and not is_epaper(entry)]
    lcd_names = [str(entry["panel"].get("controller") or "") for entry in lcd]
    choices = choose(program, carried, lcd_names + list(CHOICES))
    check_none_refused(choices, lcd, lcd_names)
    for name, want in CHOICES.items():
        check(choices[name] == want, f"{name!r} chose {choices[name]}, expected {want}")
    fallthrough = sum(1 for name in lcd_names if choices[name][0] == "fallthrough")
    print(f"spi/i80 corpus entries: {len(lcd)}, {fallthrough} still on the ILI9341 fallthrough")
    for board in boards:
        panel = board.get("panel") or {}
        if panel.get("interface") in ("spi", "i80"):
            got = choose(program, carried, [str(panel["controller"])])[str(panel["controller"])]
            check(got == ("own", LISTED_PANEL[board["id"]]), f"{board['id']} chose {got}")


def check_ids(program):
    """The chip id table against the buffer the probe reads it into."""
    ids = subprocess.run([str(program), "ids"], capture_output=True, text=True, check=True).stdout.splitlines()
    for line in ids[:-1]:
        address, length, register_length = map(int, line.split())
        check(length <= 4, f"chip id at 0x{address:02x} reads {length} bytes; the probe's buffer holds 4")
        check(1 <= register_length <= 2, f"chip id at 0x{address:02x} sends {register_length} register bytes")
    check(ids[-1].startswith("known ") and int(ids[-1].split()[1]) > 0, "the known-address table is not empty")



def table_rows(source, table, row):
    """The rows of `table` in components/board_io/`source`, as the regex `row` reads them: what a manifest generator parses."""
    text = (COMPONENT / source).read_text()
    if f"{table}[] = {{" not in text:
        sys.exit(f"{source}: the {table} table is not where test_board_io.py looks")
    return re.findall(row, text.split(f"{table}[] = {{", 1)[1].split("\n};", 1)[0])


def check_tables_json(program):
    """HW-150, HW-157: the dump of the compiled tables says what a regex over the source says, so a manifest need not parse it."""
    text = run_lines(program, "tables")[0]
    tables = json.loads(text)
    check(run_lines(program, "tables_length") == [f"{len(text)} -1"], f"tables_json reports {run_lines(program, 'tables_length')}, not {len(text)} and -1 for 20 bytes")
    check(tables["name_tokens"] == [[token, family.lower()] for token, family in
                                    table_rows("board_io_select.c", "PANEL_NUMBERS", r'\{"(\w+)", BOARD_IO_PANEL_(\w+)\}')], "tables_json: name tokens differ from the source table")
    source = (COMPONENT / "board_io_select.c").read_text().split("ILI9341_FALLTHROUGH[] = {", 1)[1].split("};", 1)[0]
    check(tables["borrowed_init_names"] == re.findall(r'"(\w+)"', source), "tables_json: borrowed-init names differ from the source table")
    check(tables["rgb_controllers"] == [[prefix, init.lower()] for prefix, init in
                                        table_rows("board_io_select.c", "RGB_CONTROLLERS", r'\{"(\w+)", BOARD_IO_RGB_INIT_(\w+)\}')], "tables_json: RGB controllers differ from the source table")
    check(tables["expanders"] == [[token, kind.lower()] for token, kind in
                                  table_rows("board_io_select.c", "EXPANDER_CHIPS", r'\{"([\w.-]+)", BOARD_IO_EXPANDER_(\w+)\}')], "tables_json: expander chips differ from the source table")
    families = table_rows("board_io_select.c", "TOUCH_FAMILIES", r'\{BOARD_IO_TOUCH_\w+, "([^"]+)", (true|false), \{([^}]*)\}\}')
    check(tables["touch"] == [{"family": name, "spi": spi == "true", "tokens": re.findall(r'"(\w+)"', tokens)} for name, spi, tokens in families],
          "tables_json: touch families differ from the source table")


def run_lines(program, *words):
    return subprocess.run([str(program), *words], capture_output=True, text=True, check=True).stdout.splitlines()


def check_support_tables(program):
    """HW-97, HW-150: touch families, expander chips and RGB controllers are tables, each row held to the compiled answer."""
    families = table_rows("board_io_select.c", "TOUCH_FAMILIES",
                          r'\{BOARD_IO_TOUCH_(\w+), "([^"]+)", (true|false), \{([^}]*)\}\}')
    names = run(program, "touch_names")
    check(sorted(name for _, name, _, _ in families) == sorted(names), f"touch families {families} against the kinds {names}")
    for _, name, _, tokens in families:
        for token in re.findall(r'"(\w+)"', tokens):
            check(classify(program, [token.upper()])[token.upper()][1] == name, f"touch token {token!r} is not {name}")
    drivers = table_rows("board_io_touch.c", "TOUCH_DRIVERS", r"\{BOARD_IO_TOUCH_(\w+), ESP_LCD_TOUCH_IO")
    check(sorted(drivers) == sorted(kind for kind, _, spi, _ in families if spi == "false"),
          f"TOUCH_DRIVERS {drivers} are the I2C families {families}")
    header = (COMPONENT / "include/board_io.h").read_text().split("BOARD_IO_EXPANDER_NONE = 0,", 1)[1].split("} board_io_expander_kind_t", 1)[0]
    header = "\n".join(line for line in header.splitlines() if not line.lstrip().startswith("#"))   # a switch line names no kind
    kinds = re.findall(r"BOARD_IO_EXPANDER_(\w+)", header)[:-1]   # up to, not including, KIND_COUNT
    chips = table_rows("board_io_select.c", "EXPANDER_CHIPS", r'\{"([\w.-]+)", BOARD_IO_EXPANDER_(\w+)\}')
    opens = table_rows("board_io_expander.c", "EXPANDER_DRIVERS", r"\{BOARD_IO_EXPANDER_(\w+), \w+, \w+\}")
    check(sorted(opens) == sorted(set(kind for _, kind in chips)) == sorted(kinds), f"expander rows {chips}, {opens} against kinds {kinds}")
    for token, kind in chips:
        got = subprocess.run([str(program), "expander", token], capture_output=True, text=True, check=True).stdout.strip()
        check(got == kind.lower(), f"expander token {token!r} is {got}, not {kind}")
    rgb = table_rows("board_io_select.c", "RGB_CONTROLLERS", r'\{"(\w+)", BOARD_IO_RGB_INIT_(\w+)\}')
    check(dict(rgb) == {"ST7701": "BUS", "ST7262": "NONE", "EK9716": "NONE"}, f"RGB controllers {rgb}: only the ST7701 has an init bus")
    for prefix, init in rgb:
        for name in (prefix, prefix.lower() + "BD3"):
            check(run(program, "rgb", name) == [str(int(init == "BUS"))], f"RGB controller {name!r} is not init {init}")
    check(run(program, "rgb", "GC9503V") == ["0"], "an RGB controller with no row gets no init, as before the table")
    ili9488 = {family: buses for _, family, buses, _ in lcdgolden.table_rows()}["ILI9488"]
    check(ili9488 == "ILI9488_SERIAL_BUS | BOARD_IO_BUS_I80", f"the ILI9488 row is on {ili9488}")


def run(program, *words):
    return subprocess.run([str(program), *map(str, words)], capture_output=True, text=True, check=True).stdout.split()


# board_io.h's enum values, as the driver prints them.
UNKNOWN, FT5X06, GT911, CST816, XPT2046, CST328 = 0, 1, 2, 3, 4, 5
TT21100, GT1151, STMPE610 = 9, 10, 11


def check_tries(program):
    """The touch chain resets once and tries a GT911 on both addresses, the board's first. @req HW-64"""
    for named, address in ((GT911, 0), (GT911, 0x5D), (GT911, 0x14), (FT5X06, 0), (CST816, 0), (UNKNOWN, 0), (XPT2046, 0),
                           (CST328, 0), (TT21100, 0), (GT1151, 0), (STMPE610, 0)):
        rows = [tuple(map(int, run(program, "tries", named, address)[i:i + 3])) for i in range(0, 12, 3)]
        what = f"tries for kind {named} at 0x{address:02x}: {rows}"
        check([r[2] for r in rows] == [1, 0, 0, 0], f"{what}: only the first attempt resets")
        gt911 = sorted(r[1] for r in rows if r[0] == GT911)
        once = named in (CST328, TT21100, GT1151)
        check(gt911 == ([0x14] if once else [0x14, 0x5D]), f"{what}: a GT911 on 0x14 always, on 0x5D too unless another I2C part is named")
        check({r[0] for r in rows} >= {FT5X06, GT911, CST816}, f"{what}: FT5x06, GT911 and CST816 each tried")
        first = rows[0]
        check(first[0] == (FT5X06 if named in (UNKNOWN, XPT2046, STMPE610) else named), f"{what}: the named family first")
        if named == GT911:
            check(first[1] == (0x14 if address == 0x14 else 0x5D), f"{what}: the board's GT911 address first")


def check_cst816_identity(program):
    """The id byte against the claimed variant: identified only when they agree. @req HW-123"""
    cases = (("CST816D", 0xB6, "D", 1), ("CST816", 0xB6, "D", 1), ("cst816s", 0xB4, "S", 1), ("CST816T", 0xB5, "T", 1),
             ("CST816S", 0xB6, "D", 0), ("CST816D", 0xB4, "S", 0), ("CST816", 0x20, "", 0), ("CST816", 0x00, "", 0),
             ("CST816D", 0xB7, "", 0), ("FT6336", 0xB6, "D", 0), ("GT911", 0xB5, "T", 0), ("", 0xB6, "D", 0))
    for claimed, byte, variant, identified in cases:
        got = run(program, "cst816", claimed or "none", byte)
        want = [str(ord(variant) if variant else 0), str(identified)]
        check(got == want, f"CST816 id 0x{byte:02X} claimed {claimed!r}: {got}, expected {want}")


def check_gt911_products(program):
    """A GT911-family product id (0x8140) names its part: 911 and the GT9271's 9271, nothing else. @req HW-64 @req HW-123"""
    cases = ((b"911\0", 911), (b"9271", 9271), (b"1158", -1), (b"917S", -1), (b"9272", -1), (b"\0\0\0\0", -1),
             (b"\xff\xff\xff\xff", -1))
    for answer, want in cases:
        got = run(program, "gt911id", *answer)
        check(got == [str(want)], f"GT911 product id {answer!r}: {got}, expected {want}")


def check_range(program):
    """A GT911's stored output range: kept, scaled from, or refused as no range. @req HW-64"""
    same, scale, unusable = 0, 1, 2
    check(run(program, "range", 0x20, 0x03, 0xE0, 0x01, 800, 480) == [str(same), "800", "480"], "800x480 matches")
    check(run(program, "range", 0x00, 0x04, 0x58, 0x02, 480, 480)[:1] == [str(scale)], "1024x600 on 480x480 scales")
    check(run(program, "range", 0, 0, 0xE0, 0x01, 800, 480)[:1] == [str(unusable)], "a zero range is unusable")
    check(run(program, "range", 0x01, 0x10, 0xE0, 0x01, 800, 480)[:1] == [str(unusable)], "4097 is unusable")
    for v, frm, to, want in ((0, 1024, 480, 0), (512, 1024, 480, 240), (1024, 1024, 480, 480), (2000, 1024, 480, 480)):
        check(run(program, "scale", v, frm, to) == [str(want)], f"scale {v} of {frm} onto {to} is {want}")


def main():
    with tempfile.TemporaryDirectory() as directory:
        program = build(directory)
        boards = list(listed_boards())
        families = check_listed(program, boards)
        corpus = check_corpus(program)
        check_choice(program, boards, families, corpus)
        check_switches(directory)
        check_epd(directory)
        check_ssd1677_part(program)
        check_epd_parallel(directory)
        check_dcs(directory)
        check_rgb666(directory)
        check_expander(program)
        check_expander_map(directory)
        check_tca95_latch(directory)
        check_shift_register(directory)
        check_tab5_holds(directory)
        check_ch32v003_lines(directory)
        check_mixed_init(directory)
        check_charge_parser(directory)
        check_frame_gate(directory)
        check_ppa_recovery(directory)
        check_coprocessor(directory)
        check_at_modem(directory)
        check_touch_spi(directory)
        check_dsi_copy(directory)
        check_new_board_files()
        check_new_board_refusals()
        check_tab5_revisions(program)
        check_cst816_identity(program)
        check_vendor_tables(program)
        check_panel_ids(program)
        check_sleep_display_off(program)
        check_power()
        check_dsi(program)
        check_ids(program)
        check_support_tables(program)
        check_tables_json(program)
        check_tries(program)
        check_range(program)
        check_gt911_products(program)
        line_failures = test_board_io_line.Failures()
        test_board_io_line.run(line_failures)
        failures.extend(line_failures)
        failures.extend(test_board_io_storage.run_all())

    for failure in failures:
        print("FAIL:", failure)
    print(f"board_io: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
