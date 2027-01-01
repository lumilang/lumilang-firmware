#!/usr/bin/env python3
# @req HW-1
"""
Checks on the generated board data.

These are the data-side counterpart to probe/test/test_logic.c, and they exist
for the same reason: several bugs that cost a flash cycle to find were visible
here the whole time. A rotation that a board file states and the generated
candidate does not carry. A backlight read from the slot the other bus uses.
A candidate whose pins were never filled in.
"""
import copy
import json
import re
import sys
import tempfile
from pathlib import Path

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
import boardgen  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools" / "harvest_boards"))
import board_documents  # noqa: E402
import boardview  # noqa: E402
import boardnvs  # noqa: E402
import display_facts  # noqa: E402
import display_sources  # noqa: E402

fails = []


def check(ok, what):
    if not ok:
        fails.append(what)


# @req HW-6
DETECT_KINDS = {"efuse-pkg-ver", "panel-id", "i2c-ack", "i2c-register",
                "gpio-input", "gpio-preset"}
DETECT_IDENTIFIES = {"board", "panel-variant", "board-revision", "family",
                     "nothing"}
DETECT_BASIS = {"transcribed", "derived"}


# @req HW-11
#
# A board's stated physics, against its own resolution.
#
# These are the same rule as the rotation and backlight checks below: a board
# file is evidence (BIZ-1), and evidence that contradicts the rest of the file
# is a transcription error rather than an unusual panel. What makes this one
# worth failing on rather than reviewing is its blast radius. lumilang/TOUCH.md is
# written in millimetres and the layout engine converts them with this number,
# so a size that is wrong here is not one wrong board - it is every touch
# target on that board, wrong in the same direction, with nothing on screen
# that looks unusual.
#
# The specific mistakes being caught, each of which has an obvious symptom
# here and none anywhere else: a diagonal transcribed in inches into a field
# that says mm (out of range by 25x), a width and height swapped or one of
# them read off the enclosure (the two axes disagree), a diagonal and a
# width/height pair that describe different panels, and a round panel whose
# resolution is not square.
SHAPES = {"rect", "round"}

# The range lumilang_set_dpi() accepts, and it is refused there for the same
# reason: 60 dpi is a television and 700 is a phone nobody is holding at arm's
# length. A board file outside it is not a panel, it is a units mistake.
DPI_MIN, DPI_MAX = 60, 700

# Most glass has square pixels, so axes that disagree by more than 3% are a
# swapped or enclosure-read size - unless panel.size_source cites the active
# area or pitch that says the pixels are not square (HW-95).
AXIS_TOL = 0.03
# Two statements of the same size - a diagonal beside a width and height, or a
# diagonal beside the vendor's inches at the top of the file - agree to 2%.
SAME_TOL = 0.02


def dpi_of(w_px, h_px, diag_mm):
    return (w_px ** 2 + h_px ** 2) ** 0.5 / (diag_mm / 25.4)


def stated_area(who, panel):
    """The active area a panel states in mm or as a pitch, or None; a half-stated one fails. @req HW-11"""
    stated_width, stated_height, pitch = panel.get("width_mm"), panel.get("height_mm"), panel.get("pixel_pitch_mm")
    if (stated_width is None) != (stated_height is None):
        check(False, f"{who}: panel states {'width_mm' if stated_width else 'height_mm'} "
                     f"and not the other - one axis is not a size")
        return None
    if pitch is not None and not (isinstance(pitch, list) and len(pitch) == 2 and all(
            isinstance(axis, (int, float)) and not isinstance(axis, bool) and axis > 0 for axis in pitch)):
        check(False, f"{who}: panel.pixel_pitch_mm is {pitch!r}, and a pitch is [x, y] in positive mm")
        return None
    return boardgen.active_area(panel)


def check_area(who, panel, area):
    """Its two densities: plausible, and apart by more than 3% only where a citation says so. @req HW-11 @req HW-95"""
    columns, rows = panel["width"], panel["height"]
    dpi_x, dpi_y = columns / (area[0] / 25.4), rows / (area[1] / 25.4)
    mean = (dpi_x + dpi_y) / 2
    said = f"{columns}x{rows} over {area[0]:g}x{area[1]:g} mm"
    check(abs(dpi_x - dpi_y) / mean <= AXIS_TOL or str(panel.get("size_source") or "").strip(),
          f"{who}: {said} is {dpi_x:.0f} dpi across and {dpi_y:.0f} dpi "
          f"down - pixels that are not square need panel.size_source "
          f"citing the active area or pitch, else one of those numbers is "
          f"not this panel's")
    check(DPI_MIN <= mean <= DPI_MAX,
          f"{who}: {said} is {mean:.0f} dpi, which "
          f"is outside {DPI_MIN}-{DPI_MAX} and is a units mistake "
          f"rather than a panel")


def check_board_physics(b):
    """One board's stated physics against its own resolution. Returns the
    fields the generated header must carry, or None for a board with no size
    to check. Also the per-board check tools/test_board_import.py runs on an
    imported board, which is in no header. @req HW-41"""
    who = b["id"]
    p = b.get("panel", {}) or {}
    w, h = p.get("width"), p.get("height")
    stated, shape = p.get("diagonal_mm"), p.get("shape")
    diagonal = boardgen.diagonal_millimetres({"panel": p})   # corner to corner of the pixel grid, a round panel's too

    # Shape is required, because nothing can derive it and because the
    # cost of the wrong answer is not symmetric: a round panel silently
    # treated as rectangular lays out into corners that are not there.
    check(shape in SHAPES,
          f"{who}: panel.shape is {shape!r}, and a board file has to say "
          f"rect or round - nothing downstream can work it out")
    if shape == "round":
        check(w == h,
              f"{who}: panel.shape is round and the resolution is {w}x{h} "
              f"- a round panel's framebuffer is square")

    if not (w and h):
        return None

    area = stated_area(who, p)
    if area:
        check_area(who, p, area)

    if diagonal is not None:
        dpi = dpi_of(w, h, diagonal)
        check(DPI_MIN <= dpi <= DPI_MAX,
              f"{who}: {w}x{h} over {diagonal} mm of diagonal is {dpi:.0f} dpi, "
              f"which is outside {DPI_MIN}-{DPI_MAX} - an inch figure in a "
              f"millimetre field reads exactly like this")
        if area:
            pair = (area[0] ** 2 + area[1] ** 2) ** 0.5
            check(abs(pair - diagonal) / diagonal <= SAME_TOL,
                  f"{who}: {area[0]:g}x{area[1]:g} mm has a diagonal of {pair:.1f} mm and "
                  f"the file states {diagonal} - two statements of one size")
        inch = b.get("diagonal_inch")
        if isinstance(inch, (int, float)):
            check(abs(inch * 25.4 - stated) / stated <= SAME_TOL,
                  f"{who}: diagonal_inch {inch} is {inch * 25.4:.1f} mm and "
                  f"panel.diagonal_mm is {stated} - the same fact twice, "
                  f"disagreeing")
    return {"width_mm": area and area[0], "height_mm": area and area[1], "diagonal_mm": diagonal, "shape": shape}


def check_display_facts(who, board):
    """@req HW-109: a board file states its diagonal, shape and technology, each from a known source."""
    panel = board.get("panel") or {}
    for problem in display_facts.problems(panel, board.get("diagonal_inch"), board.get("diagonal_inch_source"), who, board.get("diagonal_note")):
        check(False, problem)
    missing = [field for field, value in (("diagonal_inch", board.get("diagonal_inch")), ("shape", panel.get("shape")),
                                          ("tech", panel.get("tech"))) if value is None]
    check(not missing, f"{who}: a board file states its {', '.join(missing)}")


def check_physics():
    silent, n = [], 0
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text())
        if not b or not b.get("id"):
            continue
        who = b["id"]
        n += 1
        check_display_facts(who, b)
        st = check_board_physics(b)
        if st is None:
            continue
        if st["width_mm"] is None and st["diagonal_mm"] is None:
            silent.append(who)

    said = ""
    if silent:
        # Not a failure. A board whose glass nobody has published a size for
        # is a real state, and it lays out at 150 dpi with panel_dpi() saying
        # so on the console. It is surfaced here so that "nobody has looked
        # yet" and "there is nothing to look up" stay distinguishable.
        said = f", {len(silent)} stating no physical size ({', '.join(silent)})"
    print(f"physics: {n} live board(s) checked{said}")


def board_density(board):
    """dpi from a board file's physical size, across the pixel grid's diagonal."""
    panel = board.get("panel") or {}
    area, columns, rows = boardgen.active_area(panel), panel["width"], panel["height"]
    if area:
        return dpi_of(columns, rows, (area[0] ** 2 + area[1] ** 2) ** 0.5)
    return dpi_of(columns, rows, boardgen.diagonal_millimetres(board))


def touch_panel_rows(text):
    """TOUCH.md section 13's table rows as (dpi, last cell)."""
    section = text.split("## 13. The panels we design for", 1)[1].split("\n## ", 1)[0]
    cells = [[cell.strip() for cell in line.strip().strip("|").split("|")] for line in section.splitlines() if line.startswith("|")]
    return [(int(row[3]), row[-1]) for row in cells if len(row) >= 7 and row[3].isdigit()]


def check_design_panels():
    """@req UI-1: a section 13 row naming a board file states that board's density, within SAME_TOL."""
    boards = {board["id"]: board for board in map(yaml.safe_load, map(Path.read_text, sorted((ROOT / "boards").glob("*.yml"))))
              if board and board.get("id")}
    named = 0
    for dpi, source in touch_panel_rows((ROOT / "lumilang" / "TOUCH.md").read_text()):
        for board_id in set(re.findall(r"`([^`]+)`", source)) & set(boards):
            named += 1
            density = board_density(boards[board_id])
            check(abs(dpi - density) / density <= SAME_TOL,
                  f"TOUCH.md section 13 states {dpi} dpi for {board_id}, whose board file gives {density:.0f}")
    check(named >= 4, f"TOUCH.md section 13 names {named} board file(s); its table no longer parses")


def check_holds_and_nvs():
    """A hold is a level on a GPIO outside the panel's own; boardnvs carries the e-paper BUSY pin. @req HW-23"""
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text()) or {}
        ppins = set(v for v in ((b.get("panel") or {}).get("pins") or {}).values() if isinstance(v, int))
        for k, v in (b.get("hold") or {}).items():
            check(isinstance(v.get("gpio"), int) and v.get("level") in ("low", "high") and v["gpio"] not in ppins,
                  f"{path.name}: hold {k} needs an int gpio outside the panel's pins and level low|high")

    epd = yaml.safe_load((ROOT / "boards" / "nm-epd-420.yml").read_text())
    nvs = {k: v for k, _, v in boardnvs.rows(epd)}
    check(nvs["ctrl"] == "SSD1683" and nvs["s7"] == epd["panel"]["pins"]["busy"] and nvs["bus"] == 1,
          f"boardnvs: nm-epd-420 should carry SSD1683, SPI and BUSY in s7, got {nvs}")


def check_key_nvs():
    """The NVS rows a board's keys become, k0..k5 in role order. @req HW-42"""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardnvs
    nvs = {k: v for k, _, v in boardnvs.rows(yaml.safe_load((ROOT / "boards" / "nm-epd-420.yml").read_text()))}
    check([nvs[f"k{i}"] for i in range(6)] == [45, 0, -1, -1, -1, -1],   # @req HW-42
          f"boardnvs: nm-epd-420 should carry USER 45 and BOOT 0 as k0, k1, got {nvs}")
    trmnl = yaml.safe_load((ROOT / "boards" / "trmnl-og-75.yml").read_text())
    tn = {k: v for k, _, v in boardnvs.rows(trmnl)}
    check([tn[f"k{i}"] for i in range(6)] == [2, 3, 5, -1, -1, -1],   # @req HW-42: sch K2, K3, K4; the XIAO's BOOT is not declared
          f"boardnvs: trmnl-og-75 should carry K2, K3, K4 (GPIO 2, 3, 5) as k0..k2, got {tn}")


def check_battery_nvs():
    """The battery cell a board file states becomes bat0..bat3 and boardgen refuses what the firmware cannot sample. @req HW-132"""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    with_sense = yaml.safe_load((ROOT / "boards" / "trmnl-og-75.yml").read_text())
    nvs = {key: value for key, _, value in boardnvs.rows(with_sense)}
    check([nvs[f"bat{index}"] for index in range(4)] == [1, 200, 6, 0], f"boardnvs: trmnl-og-75 should carry ADC 1, divider 2.0, enable 6, lipo, got {nvs}")
    without_sense = yaml.safe_load((ROOT / "boards" / "esp32-2424s012.yml").read_text())
    nvs = {key: value for key, _, value in boardnvs.rows(without_sense)}
    check([nvs[f"bat{index}"] for index in range(4)] == [-1, 0, -1, 0], "boardnvs: a board with no sense line should carry the schema's no-battery default")
    for what, cell in (("no divider", {"adc": 1}), ("a pin off the chip", {"adc": 99, "divider": 2.0}),
                       ("an unknown chemistry", {"adc": 1, "divider": 2.0, "chemistry": "nimh"})):
        try:
            boardgen.battery_fields({"id": "x", "battery": cell})
            check(False, f"boardgen: {what} should be refused")
        except SystemExit:
            pass


BATTERY_KEYS = {"adc", "divider", "enable", "chemistry", "capacity_mah", "connector", *boardgen.BATTERY_FACTS}
PLANTED_BATTERY = """id: planted
peripherals:
  - {name: power_monitor, part: INA226, bus: touch, addr: "0x41", driver: ina226, shunt_micro_ohms: 5000, charging: positive, cells: 2}
  - {name: rtc, part: RX8130CE, bus: touch, addr: "0x32", driver: rx8130}
battery:
  charging: {part: power_monitor, rule: current_sign}   # source
"""


def battery_problems(text):
    """@req HW-183. What a board file's battery facts get wrong: a key `battery:` does not take, a fact without its source on its
    line, or one boardgen refuses; [] for a sound file."""
    board = yaml.safe_load(text) or {}
    cell = board.get("battery") or {}
    block = re.search(r"^battery:.*\n((?:[ \t].*\n?)*)", text, re.M)
    problems = [f"battery.{key} is not a battery field" for key in sorted(set(cell) - BATTERY_KEYS)]
    problems += [f"battery.{fact} needs its source in a comment on its line" for fact in boardgen.BATTERY_FACTS
                 if fact in cell and not re.search(rf"^\s+{fact}:[^#\n]*#\s*\S", block[1] if block else "", re.M)]
    try:
        boardgen.battery_sense_text({"id": "planted", **board})
    except SystemExit as refusal:
        problems.append(str(refusal))
    return problems


def check_battery_facts():
    """Each live board states its battery facts soundly, the Tab5 two through its INA226 and the TRMNL none, and each malformed
    planted file is refused, naming the fact. @req HW-183"""
    stating = {}
    for path in sorted((ROOT / "boards").glob("*.yml")):
        text = path.read_text()
        problems = battery_problems(text)
        check(problems == [], f"{path.name}: {problems}")
        sense = boardgen.battery_sense_text(yaml.safe_load(text))
        if sense:
            stating[path.stem] = sense
    check(stating == {"m5stack-tab5": "current_sign,current_sign"}, f"the boards stating battery facts changed to {stating}")
    tab5, paper = ({key: value for key, _, value in boardnvs.rows(yaml.safe_load((ROOT / "boards" / f"{name}.yml").read_text()))}
                   for name in ("m5stack-tab5", "trmnl-og-75"))
    check(tab5.get("bsense") == "current_sign,current_sign", f"boardnvs: the Tab5 stores {tab5.get('bsense')}")
    check("bsense" not in paper, "boardnvs: the TRMNL states no battery fact and stores none")
    sound = PLANTED_BATTERY.replace("charging: {part: power_monitor, rule: current_sign}   # source", "present: {pin: 12, level: low}   # source")
    planted = {
        "an unknown key": PLANTED_BATTERY.replace("charging:", "charge:"),
        "both forms": PLANTED_BATTERY.replace("rule: current_sign}", "rule: current_sign, pin: 4, level: low}"),
        "neither form": PLANTED_BATTERY.replace("{part: power_monitor, rule: current_sign}", "{level: low}"),
        "a pin off the chip": sound.replace("pin: 12", "pin: 49"),
        "another level": sound.replace("level: low", "level: edge"),
        "an absent part": PLANTED_BATTERY.replace("part: power_monitor,", "part: gauge,"),
        "a part without the reading": PLANTED_BATTERY.replace("part: power_monitor,", "part: rtc,"),
        "an orientation not stated": PLANTED_BATTERY.replace(" charging: positive,", ""),
        "an unknown rule": PLANTED_BATTERY.replace("rule: current_sign", "rule: voltage_drop"),
        "no source": PLANTED_BATTERY.replace("   # source", ""),
    }
    for what, text in [("a sound file", PLANTED_BATTERY), ("a sound pin", sound), *planted.items()]:
        found = battery_problems(text)
        if what.startswith("a sound"):
            check(found == [], f"{what} is refused: {found}")
        else:
            check(any("battery.charg" in each or "battery.present" in each for each in found), f"a planted file with {what} is not refused by its fact: {found}")
    check(boardgen.battery_sense_text(yaml.safe_load(sound)) == "-,-,12:0", "a fitted cell alone, read low, is -,-,12:0 on the line")


def check_outputs_text():
    """A discrete RGB LED with its three GPIOs and its active level becomes `out=`; a level nobody stated is never guessed. @req HW-172"""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    import boardsite
    led = {"kind": "rgb", "r": 4, "g": 16, "b": 17}
    check(boardgen.outputs_text({"leds": [{**led, "active": "low"}]}) == "rgb:4:16:17:0", "boardgen: an active-low LED should be rgb:4:16:17:0")
    check(boardgen.outputs_text({"leds": [{**led, "active": "high"}]}) == "rgb:4:16:17:1", "boardgen: an active-high LED should end in level 1")
    for what, board in (("no level", {"leds": [led]}), ("an unconnected pin", {"leds": [{**led, "g": -1, "active": "low"}]}),
                        ("a single LED", {"leds": [{"kind": "single", "pin": 4, "active": "low"}]}), ("no LED", {})):
        check(boardgen.outputs_text(board) == "", f"boardgen: {what} should give no out=")
    for what, leds in (("a pin twice", [{**led, "g": 4, "active": "low"}]), ("past GPIO 48", [{**led, "b": 49, "active": "low"}]),
                       ("two LEDs", [{**led, "active": "low"}, {**led, "r": 5, "g": 6, "b": 7, "active": "low"}])):
        try:
            boardgen.outputs_text({"id": "x", "leds": leds})
            check(False, f"boardgen: {what} should be refused")
        except SystemExit:
            pass
    relay = {"gpio": 40, "active": "high"}
    check(boardgen.outputs_text({"relays": [relay, {"gpio": 2, "active": "low"}], "leds": [{**led, "active": "low"}]})
          == "relay:40:1,relay:2:0,rgb:4:16:17:0", "boardgen: relays come first, then the LED")
    for what, board in (("a relay with no level", {"relays": [{"gpio": 40}]}), ("a variant-only relay", {"relays": [{**relay, "variants": ["Y1"]}]})):
        check(boardgen.outputs_text(board) == "", f"boardgen: {what} should give no out=")
    for what, board in (("a relay on an LED pin", {"relays": [{"gpio": 4, "active": "low"}], "leds": [{**led, "active": "low"}]}),
                        ("five relays", {"relays": [{"gpio": pin, "active": "low"} for pin in range(5)]})):
        try:
            boardgen.outputs_text({"id": "x", **board})
            check(False, f"boardgen: {what} should be refused")
        except SystemExit:
            pass
    board = boardsite.read_board_text("id: x\nrelays:\n  - {gpio: 40, variants: [Y1, Y3]}\n  - {gpio: 2, active: high}\n")
    check(boardsite.output_setup(board) == ["out=relay:2:1"], f"mksite: the small reader should keep a variant list whole, got {boardsite.output_setup(board)}")
    board = boardsite.read_board_text("id: x\nleds:   # @req HW-172\n  - {kind: rgb, r: 4, g: 16, b: 17, active: low}\n")
    check(boardsite.output_setup(board) == ["out=rgb:4:16:17:0"], f"mksite: the small reader should carry leds into out=, got {boardsite.output_setup(board)}")
    check(boardnvs.board_fields({"id": "x", **board})["out"] == "rgb:4:16:17:0", "boardnvs: the LED should reach the NVS fields")
    check_output_driver_images()


def check_parts_text():
    """A peripheral that names its driver becomes `part=` with its shunt, charging sign and cells, a clock with none; a missing value
    is refused, an unknown charging sign is 0, and the small reader of the page's line agrees. @req HW-172 @req PWR-8 @req DEV-43"""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    import boardsite
    monitor = {"name": "power_monitor", "part": "INA226", "bus": "touch", "addr": "0x41", "driver": "ina226", "shunt_micro_ohms": 5000, "charging": "positive", "cells": 2}
    check(boardgen.parts_text({"peripherals": [monitor]}) == "ina226:touch:0x41:-:5000:1:2", "boardgen: an INA226 charging positive should be ina226:touch:0x41:-:5000:1:2")
    check(boardgen.parts_text({"peripherals": [{**monitor, "charging": "negative", "int": 7}]}) == "ina226:touch:0x41:7:5000:-1:2", "boardgen: a negative sign and an interrupt")
    check(boardgen.parts_text({"peripherals": [{key: value for key, value in monitor.items() if key != "charging"}]}).endswith(":5000:0:2"),
          "boardgen: an unstated charging sign should be 0, never guessed")
    check(boardgen.parts_text({"peripherals": [{**monitor, "driver": None}, {"name": "imu", "part": "BMI270"}]}) == "", "boardgen: a peripheral with no driver gives no part=")
    clock = {"name": "rtc", "part": "RX8130CE", "bus": "touch", "addr": "0x32", "driver": "rx8130"}
    check(boardgen.parts_text({"peripherals": [monitor, clock]}) == "ina226:touch:0x41:-:5000:1:2,rx8130:touch:0x32:-", "boardgen: a clock takes no values")
    check(boardgen.parts_text({"peripherals": [{**clock, "driver": "pcf85063", "addr": "0x51", "int": 8}]}) == "pcf85063:touch:0x51:8", "boardgen: a PCF85063 with its interrupt")
    check(boardgen.parts_text({"peripherals": [{**clock, "driver": "pcf8563", "addr": "0X5A"}]}) == "pcf8563:touch:0x5a:-", "boardgen: a PCF8563, its address written lower-case")
    sensor = {"name": "light", "part": "VEML7700", "bus": "sensor", "addr": "0x10", "driver": "veml7700"}
    own_bus = {"id": "x", "buses": {"sensor": {"sda": 19, "scl": 20}, "pair": {"sda": 8, "scl": 9}}, "touch": {"pins": {"sda": 8, "scl": 9}}}
    check(boardgen.parts_text({**own_bus, "peripherals": [sensor]}) == "veml7700:19.20:0x10:-", "boardgen: a part on another declared bus names its pins")
    check(boardgen.parts_text({**own_bus, "peripherals": [{**sensor, "bus": "pair"}]}) == "veml7700:touch:0x10:-", "boardgen: a bus on the touch pins is `touch`")
    for what, board in (("an undeclared bus", {**own_bus, "peripherals": [{**sensor, "bus": "sensors"}]}), ("no buses", {"id": "x", "peripherals": [sensor]})):
        try:
            boardgen.parts_text(board)
            check(False, f"boardgen: a part on {what} should be refused")
        except SystemExit:
            pass
    bar = {"name": "touch_bar", "part": "IQS323", "bus": "touch", "addr": "0x44", "int": 3, "driver": "iqs323", "zones": [0, 2, 1]}
    check(boardgen.parts_text({"peripherals": [bar]}, in_firmware=True) == "iqs323:touch:0x44:3:0:2:1" and boardgen.parts_text({"peripherals": [bar]}) == "",
          "boardgen: a touch bar gives its RDY pin and channels in role order, to the firmware's board table only (@req HW-260)")
    for what, entry in (("no shunt", {key: value for key, value in monitor.items() if key != "shunt_micro_ohms"}), ("no cells", {**monitor, "cells": None}),
                        ("an unknown driver", {**monitor, "driver": "ina219"}), ("an unknown clock", {**clock, "driver": "bm8563"}),
                        ("a bar without zones", {**bar, "zones": None}), ("a channel twice", {**bar, "zones": [0, 0, 1]}),
                        ("a channel 3", {**bar, "zones": [0, 3, 1]}), ("a bar without RDY", {**bar, "int": None})):
        try:
            boardgen.parts_text({"id": "x", "peripherals": [entry]}, in_firmware=True)
            check(False, f"boardgen: {what} should be refused")
        except SystemExit:
            pass
    board = boardsite.read_board(ROOT / "boards/m5stack-tab5.yml")
    check(boardsite.part_setup(board) == ["part=rx8130:touch:0x32:-,ina226:touch:0x41:-:5000:-1:2"], f"mksite: the Tab5's line should carry its clock and INA226, got {boardsite.part_setup(board)}")
    board = boardsite.read_board(ROOT / "boards/waveshare-esp32-s3-smart-86-box.yml")
    check(boardsite.part_setup(board) == ["part=pcf85063:touch:0x51:-"], f"mksite: the Smart 86 Box's line should carry its PCF85063, got {boardsite.part_setup(board)}")
    check(boardnvs.board_fields({"id": "x", "peripherals": [monitor]})["part"] == "ina226:touch:0x41:-:5000:1:2", "boardnvs: the part should reach the NVS fields")
    check_epd_parallel_boards()
    check_coprocessor_link_images()
    check_part_images()
    check_firmware_only_parts()
    check_shift_register_images()
    check_epd_power_parts()
    check_light_fields()
    check_coprocessor_link_line()


def driver_image_faults(boards, fragment_lines, states, part, flag):
    """The board files that state `part` (`states(board)`) whose image class leaves its driver's `flag` off. `boards` is
    [(file name, board)], `fragment_lines(image)` the lines of that class's sdkconfig fragments. @req HW-226 @req HW-172"""
    faults = []
    for name, board in boards:
        if boardgen.is_inert(board) or not states(board):
            continue
        image = (board.get("mcu") or {}).get("image_class")
        if f"{flag}=y" not in fragment_lines(image):
            faults.append(f"{name}: states a {part}, but image class {image} does not set {flag}=y")
    return faults


def states_buzzer(board):
    """A buzzer the panel sounds (`buzzer: {pin: G, active: high|low}`); a pin listed under `buses` only reserves it."""
    return isinstance(board.get("buzzer"), dict)


def states_ws2812(board):
    """A WS2812 (`leds: [{kind: addressable}]`)."""
    return any(isinstance(led, dict) and led.get("kind") == "addressable" for led in board.get("leds") or [])


OUTPUT_DRIVERS = [   # (states, part, flag, a planted board that states it)
    (states_buzzer, "buzzer", "CONFIG_BOARD_IO_BUZZER", {"buzzer": {"pin": 45, "active": "high"}}),
    (states_ws2812, "WS2812 LED", "CONFIG_BOARD_IO_LED_STRIP", {"leds": [{"name": "rgb", "kind": "addressable", "pin": 26}]}),
]


def check_output_driver_images():
    """Every board file that states a buzzer or a WS2812 builds an image that keeps its driver, and a planted one without it is caught.
    @req HW-226 @req HW-172"""
    def fragment_lines(image):
        return [line for name in (f"sdkconfig.defaults.{image}", f"sdkconfig.{image}") if (ROOT / "panel" / name).is_file()
                for line in (ROOT / "panel" / name).read_text().splitlines()]
    boards = [(path.name, yaml.safe_load(path.read_text())) for path in sorted((ROOT / "boards").glob("*.yml"))]
    for states, part, flag, stated in OUTPUT_DRIVERS:
        faults = driver_image_faults(boards, fragment_lines, states, part, flag)
        check(faults == [], "; ".join(faults))
        planted = [("x.yml", {"id": "x", "mcu": {"image_class": "esp32s3"}, **stated})]
        check(len(driver_image_faults(planted, lambda image: [], states, part, flag)) == 1, f"a planted {part} board on a class without the driver is not caught")
        check(driver_image_faults(planted, lambda image, flag=flag: [f"{flag}=y"], states, part, flag) == [], f"a class with the {part} driver is refused")


def check_ssd1677_images():
    """A board whose panel names an SSD1677 or SSD2677 builds an image class that keeps that driver row; every other image leaves it out.
    @req HW-205"""
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text())
        controller = str((board.get("panel") or {}).get("controller") or "")
        if boardgen.is_inert(board) or not re.search(r"[12]677", controller):
            continue
        image = (board.get("mcu") or {}).get("image_class")
        fragments = [ROOT / "panel" / name for name in (f"sdkconfig.defaults.{image}", f"sdkconfig.{image}")]
        check(any("CONFIG_BOARD_IO_DRIVER_SSD1677=y" in fragment.read_text().splitlines() for fragment in fragments if fragment.is_file()),
              f"{path.name}: names {controller}, but image class {image} does not set CONFIG_BOARD_IO_DRIVER_SSD1677=y")
    check("# CONFIG_BOARD_IO_DRIVER_SSD1677 is not set" in (ROOT / "panel" / "sdkconfig.defaults").read_text().splitlines(),
          "panel/sdkconfig.defaults must leave the SSD1677 row out of images whose class carries no such board")


# @req HW-285: the probe tries maps on a board nobody has named, so it sets no power chip rail.
LEFT_OUT_OF_THE_PROBE = {"BOARD_IO_PMIC_PANEL"}


def experimental_image_faults(register, fragment, panel_defaults, probe_on, kconfig, probe_only_rows):
    """What breaks the one list of untried drivers (HW-274): the register and panel/sdkconfig.experimental name the same
    switches, each a board_io option the proven images leave out and the probe carries, and every display row only the probe
    carries is among them, so a board that needs it can be flashed."""
    named = [row["switch"] for row in register]
    faults = [f"experimental_drivers.yml and sdkconfig.experimental differ: {sorted(set(named) ^ set(fragment))}"] if set(named) != set(fragment) else []
    faults += [f"{switch}: no such board_io option" for switch in fragment if switch not in kconfig]
    faults += [f"{switch}: panel/sdkconfig.defaults must leave it out of the proven images" for switch in fragment if f"# CONFIG_{switch} is not set" not in panel_defaults]
    faults += [f"{switch}: the probe does not carry it" for switch in fragment if switch not in probe_on and switch not in LEFT_OUT_OF_THE_PROBE]
    faults += [f"{switch}: the probe must not carry it" for switch in fragment if switch in probe_on and switch in LEFT_OUT_OF_THE_PROBE]
    faults += [f"{switch}: only the probe drives this row, so the experimental images must carry it" for switch in probe_only_rows if switch not in fragment]
    return faults + register_row_faults(register)


def register_row_faults(register):
    """Each row of components/board_io/experimental_drivers.yml names its parts and counts its comparisons (HW-274)."""
    faults = [f"{row['switch']}: names no controller or expander" for row in register if not row.get("names")]
    faults += [f"{row['switch']}: unlikely needs boards and an English and a German sentence" for row in register if "unlikely" in row
               and not (row["unlikely"].get("boards") and all(isinstance(row["unlikely"].get(language), str) for language in ("en", "de")))]
    faults += [f"{row['switch']}: look_for needs an English and a German sentence" for row in register
               if not all(isinstance((row.get("look_for") or {}).get(language), str) for language in ("en", "de"))]
    return faults + [f"{row['switch']}: compared_with is a count" for row in register if not isinstance(row.get("compared_with"), int) or row["compared_with"] < 0]


def check_experimental_images():
    """The experimental images carry every untried driver and the proven ones none; a planted slip of each kind is caught. @req HW-274"""
    import driver_table
    register = yaml.safe_load((ROOT / "components/board_io/experimental_drivers.yml").read_text())["drivers"]
    panel_defaults = (ROOT / "panel" / "sdkconfig.defaults").read_text().splitlines()
    probe_on, kconfig = set(driver_table.switches_on("probe")), driver_table.kconfig_switches()
    rows = [row[0] for row in driver_table.table_rows()]
    probe_only = [switch for switch in rows if switch in probe_on and switch not in driver_table.switches_on("panel")]
    fragment = driver_table.experimental_switches()
    faults = experimental_image_faults(register, fragment, panel_defaults, probe_on, kconfig, probe_only)
    check(faults == [], "; ".join(faults))
    good = (register, fragment, panel_defaults, probe_on, kconfig, probe_only)
    for slip, planted in (("a switch the register lacks", (register[:0], *good[1:])),
                          ("a switch the proven images carry", (register, fragment, [], *good[3:])),
                          ("a probe-only row left out", (register, fragment, panel_defaults, probe_on, kconfig, [*probe_only, "BOARD_IO_DRIVER_PLANTED"])),
                          ("an unknown option", ([*register, {"switch": "BOARD_IO_PLANTED", "names": ["X"], "compared_with": 0, "look_for": {"en": "x", "de": "x"}}],
                                                 [*fragment, "BOARD_IO_PLANTED"], *good[2:]))):
        check(experimental_image_faults(*planted) != [], f"a planted slip is not caught: {slip}")
    targets = json.loads((ROOT / "plugin/targets.json").read_text())["targets"]
    check(not any(name.startswith("sdkconfig.experimental") for record in targets.values() for name in record.get("fragments", []) + record.get("psram_fragments", [])),
          "no proven image class may name panel/sdkconfig.experimental; plugc adds it for PLUG_EXPERIMENTAL=1 only")


def class_sets(board, option):
    """Whether the panel fragments of a board file's image class turn a Kconfig option on."""
    image = (board.get("mcu") or {}).get("image_class")
    fragments = [ROOT / "panel" / name for name in (f"sdkconfig.defaults.{image}", f"sdkconfig.{image}")]
    return any(f"{option}=y" in fragment.read_text().splitlines() for fragment in fragments if fragment.is_file())


# @req HW-248. The lines epd_parallel_config_t takes, by the name a board's `other:` list gives each pin.
EPD_PARALLEL_LINES = {"clock": "epd_clock", "start_horizontal": "epd_start_horizontal", "gate_clock": "epd_gate_clock",
                      "latch": "epd_latch", "start_vertical": "epd_start_vertical", "data_command": "epd_dummy_dc"}
# What each reference board's data leaves to another part than a GPIO: the line, then who carries it.
EPD_PARALLEL_ELSEWHERE = {
    "m5stack_papers3": {"data_command": "a free pin the board names (GPIO47 is its microSD chip select)"},
    "m5stack_paperdiy": {"data_command": "a free pin the board names (the FPC-SPI chip select without an accessory)"},
    "lilygo_t5s3_pro": {},
    "lilygo_t5s3_epd47": {"latch": "the 74HCT4094 shift register", "start_vertical": "the 74HCT4094 shift register",
                          "data_command": "the start pulse on the i80 D/C line"},
    "epdiy_v7_ed133ut2": {"data_command": "a free pin the board names (no epdiy source states one)"},
    "trmnl_x": {},
}


def is_parallel_epaper(board):
    panel = board.get("panel") or {}
    return bool(panel.get("parallel")) and (str(panel.get("gamut", "")).startswith("gray") or panel.get("tech") == "epaper")


def epd_parallel_settings(board):
    """(settings epd_parallel_config_t takes from a board's data, the lines it leaves to another part). @req HW-248"""
    panel, pins = board.get("panel") or {}, {entry["name"]: entry["pin"] for entry in board.get("other") or [] if "pin" in entry}
    parallel = panel.get("parallel") or {}
    settings = {"width": panel.get("width"), "height": panel.get("height"), "bus_width": parallel.get("bus_width"),
                "data": list((board.get("pins") or {}).get("data") or []), "pclk_hz": parallel.get("pclk_hz"),
                "line_padding_clocks": parallel.get("line_padding_clocks", 0), "mirror_x": bool(panel.get("mirror_x"))}
    settings.update({field: pins[name] for field, name in EPD_PARALLEL_LINES.items() if name in pins})
    return settings, sorted(field for field in EPD_PARALLEL_LINES if field not in settings)


def check_epd_parallel_boards():
    """Every reference board with a raw parallel e-paper carries the bus epd_parallel.c needs, and names every other line or leaves
    it to the part EPD_PARALLEL_ELSEWHERE says; a board file with such a panel builds an image class that keeps the driver, and no
    other image does. @req HW-248"""
    found = {}
    for path in sorted((ROOT / "boards" / "reference" / "boards").glob("*.yaml")):
        board = yaml.safe_load(path.read_text())
        if not is_parallel_epaper(board):
            continue
        settings, missing = epd_parallel_settings(board)
        found[board["id"]] = missing
        check(settings["bus_width"] in (8, 16) and len(settings["data"]) == settings["bus_width"],
              f"{path.name}: a {settings['bus_width']}-bit bus with {len(settings['data'])} data pins")
        check(settings["width"] % 4 == 0 and settings["pclk_hz"], f"{path.name}: width {settings['width']} and pixel clock {settings['pclk_hz']}")
    check({board: sorted(lines) for board, lines in EPD_PARALLEL_ELSEWHERE.items()} == found,
          f"parallel e-paper boards and the lines they leave to other parts: {found}")
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text())
        if boardgen.is_inert(board) or not is_parallel_epaper(board):
            continue
        check(class_sets(board, "CONFIG_BOARD_IO_DRIVER_EPD_PARALLEL"),
              f"{path.name}: has a raw parallel e-paper, but its image class does not set CONFIG_BOARD_IO_DRIVER_EPD_PARALLEL=y")
    check("# CONFIG_BOARD_IO_DRIVER_EPD_PARALLEL is not set" in (ROOT / "panel" / "sdkconfig.defaults").read_text().splitlines(),
          "panel/sdkconfig.defaults must leave the parallel e-paper driver out of images whose class carries no such board")


def check_cascade_images():
    """A board whose SSD1683 glass is wider than one controller's 400 sources has the cascade in its image class or in the experimental
    images it is then offered; the proven ones leave it out. @req HW-236 @req HW-274"""
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text())
        panel = board.get("panel") or {}
        if boardgen.is_inert(board) or "1683" not in str(panel.get("controller") or "") or int(panel.get("width") or 0) <= 400:
            continue
        check("CONFIG_BOARD_IO_DRIVER_SSD1683_CASCADE=y" in class_fragments_text(board).splitlines(),
              f"{path.name}: a {panel.get('width')}-wide SSD1683 glass, but no image sets CONFIG_BOARD_IO_DRIVER_SSD1683_CASCADE=y")
    check("# CONFIG_BOARD_IO_DRIVER_SSD1683_CASCADE is not set" in (ROOT / "panel" / "sdkconfig.defaults").read_text().splitlines(),
          "panel/sdkconfig.defaults must leave the SSD1683 cascade out of images whose class carries no such board")


SHIFT_CHIPS = {"74HC4094", "74HCT4094"}


def shift_pins_ok(block):
    """Data, clock and strobe are three distinct GPIOs 0-48. @req HW-231"""
    pins = [block.get(line) for line in ("data", "clock", "strobe")]
    return all(isinstance(pin, int) and not isinstance(pin, bool) and 0 <= pin <= 48 for pin in pins) and len(set(pins)) == 3


def shift_outputs_ok(outputs, roles):
    """Up to eight outputs, QP0 first, each one of `roles` or `-`, at least one role and none twice. @req HW-231"""
    if not isinstance(outputs, list) or len(outputs) > 8:
        return False
    named = [output for output in outputs if output != "-"]
    return bool(named) and len(set(named)) == len(named) and set(named) <= roles


def shift_register_problems(board, image_lines):
    """What is wrong with a board file's `shift_register:` block, against board_io_shift_register.c's role names and the
    image class that must keep CONFIG_BOARD_IO_SHIFT_REGISTER on. @req HW-231"""
    block = board.get("shift_register")
    if block is None:
        return []
    source = (ROOT / "components/board_io/board_io_shift_register.c").read_text()
    roles = set(re.findall(r'\[BOARD_IO_SHIFT_\w+\] = "(\w+)"', source))
    findings = [(str(block.get("chip")) in SHIFT_CHIPS, f"chip {block.get('chip')} is none of {sorted(SHIFT_CHIPS)}"),
                (shift_pins_ok(block), "data, clock and strobe are not three distinct GPIOs 0-48"),
                (shift_outputs_ok(block.get("outputs"), roles), f"outputs {block.get('outputs')} are not up to eight of {sorted(roles)} or '-'"),
                ("CONFIG_BOARD_IO_SHIFT_REGISTER=y" in image_lines,
                 f"image class {(board.get('mcu') or {}).get('image_class')} does not set CONFIG_BOARD_IO_SHIFT_REGISTER=y")]
    return [problem for ok, problem in findings if not ok]


def check_shift_register_images():
    """Every board file that declares a shift register states it whole, and its image class keeps the driver; the panel's
    default leaves it out, so no other image grows. @req HW-231"""
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text()) or {}
        image = (board.get("mcu") or {}).get("image_class")
        lines = [line for name in (f"sdkconfig.defaults.{image}", f"sdkconfig.{image}") if (ROOT / "panel" / name).is_file()
                 for line in (ROOT / "panel" / name).read_text().splitlines()]
        for problem in shift_register_problems(board, lines):
            check(False, f"{path.name}: shift_register: {problem}")
    # The LILYGO T5 4.7 inch S3's latch (LilyGo-EPD47 05491f9e src/ed047tc1.h and ed047tc1.c push_cfg), planted with each slip.
    planted = {"shift_register": {"chip": "74HCT4094", "data": 13, "clock": 12, "strobe": 0,
                                  "outputs": ["latch_enable", "supply_disable", "positive_supply", "negative_supply", "gate_start",
                                              "scan_direction", "mode", "output_enable"]}}
    flag = ["CONFIG_BOARD_IO_SHIFT_REGISTER=y"]
    check(shift_register_problems(planted, flag) == [], f"the T5 4.7's latch is refused: {shift_register_problems(planted, flag)}")
    block = planted["shift_register"]
    for what, changed, lines in (("another chip", {**block, "chip": "74HC595"}, flag), ("a pin twice", {**block, "strobe": 13}, flag),
                                 ("a pin past 48", {**block, "data": 49}, flag), ("an unknown role", {**block, "outputs": ["strobe"]}, flag),
                                 ("a role twice", {**block, "outputs": ["mode", "mode"]}, flag),
                                 ("nine outputs", {**block, "outputs": block["outputs"] + ["-"]}, flag),
                                 ("no role", {**block, "outputs": ["-"]}, flag), ("the image class without the driver", block, [])):
        check(shift_register_problems({"shift_register": changed}, lines) != [], f"a shift register with {what} is taken")


# @req HW-215 @req HW-273. The board_io switch that links a UART co-processor of each framing.
UART_LINK_SWITCHES = {"cobs": "BOARD_IO_COPROCESSOR_LINK", "at": "BOARD_IO_AT_MODEM"}


def check_coprocessor_link_images():
    """Every board file that declares a co-processor on a UART builds an image whose class keeps its framing's link, and the
    panel's default leaves each link out; the SenseCAP Indicator's and the TRMNL X's reference entries state their links.
    @req HW-215 @req HW-273"""
    default = (ROOT / "panel" / "sdkconfig.defaults").read_text().splitlines()
    for switch in UART_LINK_SWITCHES.values():
        check(f"# CONFIG_{switch} is not set" in default, f"panel/sdkconfig.defaults must leave CONFIG_{switch} out")
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text())
        link = board.get("coprocessor") or {}
        if boardgen.is_inert(board) or link.get("transport") != "uart":
            continue
        switch = UART_LINK_SWITCHES.get(link.get("framing"), "a link board_io has")
        check(class_sets(board, f"CONFIG_{switch}"), f"{path.name}: declares a UART co-processor, but its image class does not set CONFIG_{switch}=y")
    for name, stated in (("seeed_sensecap_indicator_d1", {"chip": "RP2040", "transport": "uart", "framing": "cobs", "baud": 115200, "tx": 19, "rx": 20}),
                         ("trmnl_x", {"chip": "ESP32-C5", "transport": "uart", "framing": "at", "baud": 115200, "tx": 43, "rx": 44,
                                      "rts": 2, "cts": 1})):
        entry = yaml.safe_load((ROOT / f"boards/reference/boards/{name}.yaml").read_text())
        check(entry.get("coprocessor") == stated, f"{name} states its co-processor link: {entry.get('coprocessor')}")


def class_switch(image, switch):
    """Whether `switch` ends up on in image class `image`: sdkconfig.defaults, then each of the class's fragments, each followed by
    its .<chip> file, as ESP-IDF reads SDKCONFIG_DEFAULTS (plugin/plugc.py); the last line naming the switch wins."""
    target = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"][image]
    names = [name for fragment in ["sdkconfig.defaults", *target.get("fragments", [])] for name in (fragment, f"{fragment}.{target['chip']}")]
    state = None
    for path in (ROOT / "panel" / name for name in names):
        for line in path.read_text().splitlines() if path.is_file() else []:
            state = True if line == f"{switch}=y" else False if line in (f"{switch}=n", f"# {switch} is not set") else state
    return bool(state)


def part_switches_of(board):
    """The switches an image needs for the parts a board file names: its part= chips, a presence sensor's wake source, a charger's pin."""
    text = boardgen.parts_text(board, in_firmware=True)
    chips = [chip for chip in boardgen.PART_FLAGS if f"{chip}:" in text]
    for chip in chips:
        check(chip not in boardgen.PARTS_ONLY_IN_FIRMWARE or chip not in boardgen.parts_text(board), f"{board['id']}: a composed line must not name {chip} yet")
    switches = {boardgen.PART_FLAGS[chip] for chip in chips}
    if any(source.get("class") == "presence" for source in (board.get("wake") or {}).get("sources") or []):   # @req DEV-71
        switches.add("CONFIG_PANEL_SENSOR_PRESENCE")
    if (board.get("buses") or {}).get("encoder"):   # @req HW-42
        switches.add("CONFIG_PANEL_KNOB")
    if any(":" in fact for fact in boardgen.battery_sense_text(board).split(",")[:2]):   # @req PWR-14
        switches.add("CONFIG_PANEL_CHARGE_STATUS")
    return switches


def check_part_images():
    """Every board whose file names a switched part builds an image that keeps its driver, and an image class keeps a driver only
    when one of its boards names it, so the others keep their size. @req DEV-67 @req DEV-43 @req PWR-8 @req PWR-11 @req PWR-12 @req PWR-13
    @req HW-237 @req HW-260"""
    boards = [yaml.safe_load(path.read_text()) for path in sorted((ROOT / "boards").glob("*.yml"))]
    needed = {(board["mcu"]["image_class"], switch) for board in boards if not boardgen.is_inert(board) for switch in part_switches_of(board)}
    targets = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]
    # @req HW-208 - a revision class (esp32p4-rev3) carries its chip class's boards, picked by the revision the chip reports
    needed |= {(image, switch) for image, target in targets.items() if target.get("chip_revisions") and image != target["chip"]
               for owner, switch in needed if owner == target["chip"]}
    for image, switch in (("esp32s3", "CONFIG_PANEL_SENSOR_AHT20"), ("esp32p4", "CONFIG_BOARD_IO_MOTION_BMI270"), ("esp32s3", "CONFIG_BOARD_IO_MOTION_QMI8658"), ("esp32p4", "CONFIG_PANEL_POWER_INA226"),
                          ("esp32s3", "CONFIG_PANEL_CLOCK_CHIP")):
        check((image, switch) in needed, f"no {image} board names the part behind {switch}: {needed}")
    for image in targets:
        for switch in sorted({*boardgen.PART_FLAGS.values(), "CONFIG_PANEL_CHARGE_STATUS", "CONFIG_PANEL_SENSOR_PRESENCE"}):
            on, wanted = class_switch(image, switch), (image, switch) in needed
            check(on == wanted, f"image class {image}: {switch} is {'on' if on else 'off'}, but {'a' if wanted else 'no'} board of it needs it")


def check_firmware_only_parts():
    """The parts no composed line names yet reach board_keys.h alone. @req DEV-44 @req PWR-11 @req PWR-12 @req PWR-13"""
    for chip in (*boardgen.MOTION_PARTS, *boardgen.POWER_PARTS):
        part = {"name": "part", "bus": "touch", "addr": "0x34", "int": 5, "driver": chip}
        check(boardgen.parts_text({"id": "x", "peripherals": [part]}, in_firmware=True) == f"{chip}:touch:0x34:5"
              and boardgen.parts_text({"id": "x", "peripherals": [part]}) == "", f"boardgen: {chip} reaches board_keys.h and no composed line")


def check_epd_power_parts():
    """An e-paper PMIC's VCOM and expander pins reach board_keys.h's part= text and no composed line, a value missing is
    refused. @req HW-237"""
    supply = {"name": "panel_power", "part": "TPS65185", "bus": "touch", "addr": "0x68", "driver": "tps65185", "vcom_millivolts": 1600,
              "expander_pins": {"wakeup": 13, "pwrup": 11, "vcom_ctrl": 12}}   # boards/reference's T5 S3 Pro
    check(boardgen.parts_text({"peripherals": [supply]}, in_firmware=True) == "tps65185:touch:0x68:-:1600:13:11:12",
          "boardgen: the T5 S3 Pro's TPS65185 should be tps65185:touch:0x68:-:1600:13:11:12")
    check(boardgen.parts_text({"peripherals": [supply]}) == "", "boardgen: no composed line names a PMIC yet")
    check(boardgen.parts_text({"peripherals": [{**supply, "vcom_millivolts": "stored"}]}, in_firmware=True) == "tps65185:touch:0x68:-:-1:13:11:12",
          "boardgen: a VCOM stored in the chip should be -1")
    for what, entry in (("no VCOM", {**supply, "vcom_millivolts": None}), ("no PWRUP pin", {**supply, "expander_pins": {"wakeup": 13, "vcom_ctrl": 12}}),
                        ("a VCOM given as a word", {**supply, "vcom_millivolts": "1600"}), ("no pins", {**supply, "expander_pins": None}), ("pins as a list", {**supply, "expander_pins": [13, 11, 12]})):
        try:
            boardgen.parts_text({"id": "x", "peripherals": [entry]}, in_firmware=True)
            check(False, f"boardgen: {what} should be refused")
        except SystemExit:
            pass


def check_it8951_images():
    """A board whose panel names an IT8951 has its driver in its image class or in the experimental images it is then offered; the
    proven ones leave it out. @req HW-241 @req HW-274"""
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text())
        controller = str((board.get("panel") or {}).get("controller") or "")
        if boardgen.is_inert(board) or "8951" not in controller:
            continue
        check("CONFIG_BOARD_IO_DRIVER_IT8951=y" in class_fragments_text(board).splitlines(),
              f"{path.name}: names {controller}, but no image sets CONFIG_BOARD_IO_DRIVER_IT8951=y")
    check("# CONFIG_BOARD_IO_DRIVER_IT8951 is not set" in (ROOT / "panel" / "sdkconfig.defaults").read_text().splitlines(),
          "panel/sdkconfig.defaults must leave the IT8951 row out of images whose class carries no such board")


def check_light_fields():
    """A light sensor on an ADC pin reaches light= and the NVS fields with its circuit, and boardgen refuses one it cannot read. @req DEV-69"""
    divider = {"name": "light", "kind": "photoresistor", "adc": 34, "load_ohms": 1000000, "pull_up_ohms": 1000000}
    board = {"id": "x", "sensors": [divider]}
    check(boardgen.light_fields(board) == [34, 2, 1000000, 1000000, -1, -1], f"a divider's fields, got {boardgen.light_fields(board)}")
    switched = {"id": "x", "sensors": [{"name": "light", "kind": "phototransistor", "adc": 3, "load_ohms": 10000, "power": {"gpio": 21, "level": "low"}}]}
    check(boardgen.light_fields(switched) == [3, 1, 10000, -1, 21, 0], f"a switched sensor's fields, got {boardgen.light_fields(switched)}")
    check(boardnvs.board_fields(board)["light"] == [34, 2, 1000000, 1000000, -1, -1], "boardnvs: the light sensor should reach the NVS fields")
    check(boardgen.light_fields({"id": "x", "sensors": [{"name": "climate", "driver": "aht20"}]}) is None, "a board without an adc sensor has none")
    for change in ({"kind": "ldr"}, {"pull_up_ohms": None}, {"adc": 49}, {"load_ohms": 0}, {"power": {"gpio": 34, "level": "high"}}):
        broken = {"id": "x", "sensors": [{**divider, **change}]}
        try:
            boardgen.light_fields(broken)
            check(False, f"light_fields should refuse {change}")
        except SystemExit:
            pass


def check_coprocessor_link_line():
    """A board file's COBS UART co-processor reaches the NVS fields and the page's line as colink=tx,rx, and another framing or
    rate is refused. @req DEV-70"""
    import boardsite
    link = {"chip": "RP2040", "transport": "uart", "framing": "cobs", "baud": 115200, "tx": 19, "rx": 20}
    check(boardnvs.board_fields({"id": "x", "coprocessor": link})["colink"] == [19, 20], "boardnvs: a uart co-processor's tx and rx should reach colink")
    check(boardnvs.board_fields({"id": "x"})["colink"] is None, "boardnvs: a board without a co-processor states no colink")
    check(boardsite.coprocessor_setup({"id": "x", "coprocessor": link}) == ["colink=19,20"], "mksite: the page's line should carry colink=19,20")
    check(boardsite.coprocessor_setup({"id": "x", "coprocessor": {**link, "baud": 9600}}) == [], "mksite: another rate puts no colink on the line")
    for wrong in ({"baud": 9600}, {"framing": "slip"}, {"rx": None}):
        try:
            boardgen.coprocessor_link_pins({"id": "x", "coprocessor": {**link, **wrong}})
            check(False, f"boardgen: a uart co-processor with {wrong} should be refused")
        except SystemExit:
            pass


def check_backlight_pwm():
    """A board file's backlight PWM is a rate board_io takes, has its source on the same line, sits on a GPIO backlight of its own,
    and reaches the NVS image and the page's line as blhz; a board that states none carries none. @req HW-180"""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardsite
    header = (ROOT / "components" / "board_io" / "include" / "board_io_backlight.h").read_text()
    low, high = (int(re.search(rf"#define BOARD_IO_BACKLIGHT_RATE_{end} (\d+)", header)[1]) for end in ("MIN", "MAX"))
    stating = []
    for path in sorted((ROOT / "boards").glob("*.yml")):
        text = path.read_text()
        board = yaml.safe_load(text) or {}
        panel = board.get("panel") or {}
        nvs = {key: value for key, _, value in boardnvs.rows(board)} if panel.get("interface") else {}
        if "backlight_pwm_hz" not in panel:
            check(nvs.get("blhz", 0) == 0, f"boardnvs: {path.name} states no backlight PWM and should store none, got {nvs.get('blhz')}")
            continue
        stating.append(board["id"])
        rate = panel["backlight_pwm_hz"]
        check(type(rate) is int and low <= rate <= high, f"{path.name}: backlight_pwm_hz {rate!r} is not a whole number of hertz from {low} to {high}")
        check(re.search(r"^\s*backlight_pwm_hz:[^#\n]*#\s*\S", text, re.M), f"{path.name}: backlight_pwm_hz needs its source in a comment on its line")
        check(type((panel.get("pins") or {}).get("backlight")) is int, f"{path.name}: backlight_pwm_hz needs a GPIO backlight of its own")
        check(not (board.get("io_expander") or {}).get("backlight"), f"{path.name}: an expander's backlight only switches")
        check(nvs.get("blhz") == rate, f"boardnvs: {path.name} should store blhz {rate}, got {nvs.get('blhz')}")
        line = boardsite.board_setup(boardsite.read_board_text(text), unverified_ok=True) or ""
        check(f" blhz={rate}" in line, f"mksite: {path.name}'s page line should carry blhz={rate}")
    check(stating == ["esp32-4848s040c", "m5stack-tab5", "waveshare-esp32-s3-smart-86-box", "waveshare-p4-7b"], f"the boards that state a backlight PWM changed to {stating}; each needs its own glass test first")


# @req HW-192
def check_rotation_shown():
    """A board file's shown rotation is a quarter turn that reaches the NVS image and the page's line as `rot` beside the
    mounting's `rotm`; a board that states none stores `rot` as it stores `rotm`; the fleet lays a document out on the shown screen."""
    sys.path.insert(0, str(ROOT / "tools"))
    import fleetboards
    import boardsite
    stating = []
    for path in sorted((ROOT / "boards").glob("*.yml")):
        text = path.read_text()
        board = yaml.safe_load(text) or {}
        panel = board.get("panel") or {}
        if not panel.get("interface"):
            continue
        nvs = {key: value for key, _, value in boardnvs.rows(board)}
        _, mount, shown = boardgen.rotation_of(panel)
        line = " " + (boardsite.board_setup(boardsite.read_board_text(text), unverified_ok=True) or "") + " "
        check(nvs["rotm"] == mount, f"boardnvs: {path.name} should store rotm {mount}, got {nvs['rotm']}")
        if shown is None:
            check(nvs["rot"] == mount and " rot=" not in line, f"{path.name} states no shown rotation and should store and send none: rot {nvs['rot']}")
            continue
        stating.append(board["id"])
        check(nvs["rot"] == shown, f"boardnvs: {path.name} should store rot {shown}, got {nvs['rot']}")
        check(f" rot={shown} " in line, f"mksite: {path.name}'s page line should carry rot={shown}")
    check(stating == ["m5stack-tab5"], f"the boards that state a shown rotation changed to {stating}; each needs its own glass test first")
    tab5 = yaml.safe_load((ROOT / "boards" / "m5stack-tab5.yml").read_text())
    check(boardgen.rotation_of(tab5["panel"]) == ({}, 0, 90), f"the Tab5 is mounted unturned and shown landscape, got {boardgen.rotation_of(tab5['panel'])}")
    upright = copy.deepcopy(tab5)
    del upright["panel"]["rotation_shown"]
    screens = [(profile["w"], profile["h"]) for profile in map(fleetboards.profile, (tab5, upright))]
    check(screens == [(1280, 720), (720, 1280)], f"the fleet lays the Tab5 out landscape, and portrait without its shown rotation: {screens}")
    for value in (45, "90", True, -90, 360):
        try:
            boardgen.rotation_of({"rotation_shown": value})
            check(False, f"boardgen: rotation_shown {value!r} should be refused")
        except SystemExit as refusal:
            check("panel.rotation_shown" in str(refusal), f"boardgen: the refusal should name the key, got {refusal}")


# @req HW-1. Misspelt keys planted into real board files, each at a real key's line: (file, the key, its typo, the line's
# key the refusal says it is probably meant to be). The typos stay out of `.get()` here: this file's gets are a reader.
PANEL_TYPOS = (("waveshare-esp32-s3-smart-86-box.yml", "panel.pins.backlight_active", "backlight_activ", "backlight_active"),
               ("dis08070h.yml", "panel.timing.pclk_hz", "pcllk_hz", "pclk_hz"),
               ("waveshare-esp32-s3-smart-86-box.yml", "panel.note", "xnote", "note"),
               ("m5stack-tab5.yml", "panel.backlight_pwm_hz", "backlight_pwm_hzz", "backlight_pwm_hz"),
               ("m5stack-tab5.yml", "panel.rotation_shown", "rotation_shwn", "rotation_shown"))


def check_panel_keys():
    """Every key under a board file's panel: is one a reader reads or PANEL_RECORDED holds, and a misspelt one is refused with
    its file, line and the key it is probably meant to be. @req HW-1 (display-fleet#2933)"""
    import panelkeys
    files = sorted((ROOT / "boards").glob("*.yml"))
    check(panelkeys.panel_key_refusals(files) == [], f"a board file states a panel key nothing reads: {panelkeys.panel_key_refusals(files)}")
    reads, stated = panelkeys.panel_reads(), {key.removeprefix("panel.") for path in files for key in panelkeys.panel_keys_of(path.read_text())}
    for recorded in set(panelkeys.PANEL_RECORDED) - {"note"}:
        check(recorded in stated and recorded.rsplit(".", 1)[-1] not in reads,
              f"PANEL_RECORDED {recorded!r} is {'read by a reader' if recorded in stated else 'in no board file'}: drop it")
    with tempfile.TemporaryDirectory() as scratch:
        for number, (name, key, typo, meant) in enumerate(PANEL_TYPOS):
            text = (ROOT / "boards" / name).read_text()
            line = panelkeys.panel_keys_of(text)[key]
            lines = text.splitlines(True)
            lines[line - 1] = lines[line - 1].replace(key.rsplit(".", 1)[1] + ":", typo + ":", 1)
            planted = Path(scratch) / f"{number}-{name}"
            planted.write_text("".join(lines))
            refusals = panelkeys.panel_key_refusals([planted])
            check(len(refusals) == 1 and refusals[0].startswith(f"{planted}:{line}: {key.rsplit('.', 1)[0]}.{typo} ")
                  and f"spell it `{meant}`" in refusals[0], f"{name}: {typo} for {key} should be refused at line {line}, got {refusals}")
        try:
            panelkeys.refuse_panel_keys(scratch)
            stopped = ""
        except SystemExit as refusal:
            stopped = str(refusal)
        check(stopped.count("\n") == len(PANEL_TYPOS) - 1, f"the refusal should name every misspelt key at once, got {stopped!r}")


def check_touch_clock():
    """A board file's touch.freq_hz is an I2C clock the schema's `thz` takes, has its source on the same line, sits on an
    I2C touch bus, and reaches the NVS image and the page's line as thz; a board that states none carries none. @req HW-64"""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardsite
    low, high = boardnvs.board_setup.SETUP_FIELDS["thz"]["range"]
    stating = []
    for path in sorted((ROOT / "boards").glob("*.yml")):
        text = path.read_text()
        board = yaml.safe_load(text) or {}
        touch = board.get("touch") or {}
        nvs = {key: value for key, _, value in boardnvs.rows(board)} if (board.get("panel") or {}).get("interface") else {}
        line = boardsite.board_setup(boardsite.read_board_text(text), unverified_ok=True) or ""
        if "freq_hz" not in touch:
            check(nvs.get("thz", 0) == 0, f"boardnvs: {path.name} states no touch clock and should store none, got {nvs.get('thz')}")
            check(" thz=" not in line, f"mksite: {path.name} states no touch clock, but its page line carries thz")
            continue
        stating.append(board["id"])
        rate = touch["freq_hz"]
        check(type(rate) is int and low < rate <= high, f"{path.name}: touch.freq_hz {rate!r} is not a whole number of hertz above {low} up to {high}")
        check(re.search(r"^\s*freq_hz:[^#\n]*#\s*\S", text, re.M), f"{path.name}: touch.freq_hz needs its source in a comment on its line")
        check(touch.get("bus") == "i2c", f"{path.name}: touch.freq_hz is an I2C clock, but the touch bus is {touch.get('bus')!r}")
        check(nvs.get("thz") == rate, f"boardnvs: {path.name} should store thz {rate}, got {nvs.get('thz')}")
        check(f" thz={rate}" in line, f"mksite: {path.name}'s page line should carry thz={rate}")
    check(stating == ["esp32-4848s040c", "waveshare-esp32-s3-smart-86-box", "waveshare-p4-7b"],
          f"the boards that state a touch clock changed to {stating}; each needs its own glass test first")
    display = (ROOT / "panel" / "main" / "panel_display.c").read_text()
    check("c->touch_clock_hz" in display and not any(f'"{board_id}"' in display for board_id in stating),
          "panel_display.c should clock touch from the configuration's thz, not by comparing a board id (#3263)")


# @req HW-155
def driver_only_files(directory):
    return [path.name for path in sorted(Path(directory).glob("*.yml")) if "driver_only" in (yaml.safe_load(path.read_text()) or {})]


def check_no_driver_only_file():
    """A board file is a live board: a driver-only board is a corpus entry, because nothing flashes or offers it."""
    check(not driver_only_files(ROOT / "boards"), f"`driver_only` belongs on a reference entry, not on {driver_only_files(ROOT / 'boards')}")
    with tempfile.TemporaryDirectory() as scratch:
        (Path(scratch) / "x.yml").write_text("id: x\ndriver_only: true\n")
        check(driver_only_files(scratch) == ["x.yml"], "a board file that says driver_only is not found")


def check_board_declarations():
    check_no_driver_only_file()
    check_outputs_text()
    check_parts_text()
    check_ssd1677_images()
    check_experimental_images()
    check_cascade_images()
    check_it8951_images()
    check_battery_facts()
    check_backlight_pwm()
    check_rotation_shown()
    check_panel_keys()
    check_touch_clock()
    check_holds_and_nvs()
    check_keys()
    check_keys_line()

    check_key_nvs()
    check_battery_nvs()

SENSOR_DRIVERS = {"aht20", "aht30"}
SENSOR_MEASURES = {"temperature_c", "humidity_pct"}


def flat_pins(v):
    """Every int in a pin map, whatever its nesting."""
    if isinstance(v, bool):
        return []
    if isinstance(v, int):
        return [v]
    vals = v.values() if isinstance(v, dict) else v if isinstance(v, list) else []
    return [p for x in vals for p in flat_pins(x)]


def check_one_sensor(who, b, s):
    pw = s.get("power") or {}
    check(s.get("bus") in boardgen.i2c_buses(b),
          f"{who}: sensor {s.get('chip')} names bus {s.get('bus')!r}, which is not a buses: entry with sda and scl or `touch`")
    check(isinstance(s.get("addr"), str) and 0x08 <= int(s["addr"], 0) <= 0x77,
          f"{who}: sensor {s.get('chip')} addr must be a quoted 7-bit hex string like \"0x38\"")
    check(set(s.get("measures") or []) and set(s["measures"]) <= SENSOR_MEASURES,
          f"{who}: sensor {s.get('chip')} measures {s.get('measures')} - one of {sorted(SENSOR_MEASURES)}")
    check(s.get("driver") in (None, *SENSOR_DRIVERS), f"{who}: sensor driver {s.get('driver')!r} is not one the panel has")
    if s.get("driver") and pw:
        check(isinstance(pw.get("gpio"), int) and pw.get("level") in ("low", "high"),
              f"{who}: a read sensor's power is {{gpio, level: low|high}}, the rail the panel switches, or absent for a supply always on")


def check_sensors_and_peripherals():
    """A declared sensor is readable from its own file; a declared peripheral takes no pin the panel or a bus has. @req HW-47"""
    for b in live_boards():
        who = b["id"]
        for s in b.get("sensors") or []:
            check_one_sensor(who, b, s)
        taken = set(flat_pins((b.get("panel") or {}).get("pins"))) | set(flat_pins(b.get("buses")))
        i2s = [p for per in b.get("peripherals") or [] for p in flat_pins(per.get("i2s"))]
        check(len(i2s) == len(set(i2s)) and not set(i2s) & taken,
              f"{who}: a peripheral's i2s pins {i2s} repeat or sit on a panel or bus pin")


# @req HW-48. Every file in boards/ -> (buses {name: (sda, scl)}, parts {(bus, addr)}) as it declares them today.
# A new board file is added here, so it cannot reach main without passing the I2C checks.
I2C_TABLE = {
    "dis03024h": ({"i2c_crowtail": (22, 21)}, set()),   # the Crowtail port; no part declared on it
    "dis08070h": ({"touch": (19, 20)}, {("touch", 0x5D), ("touch", 0x18)}),   # GT911; V3's PCA9557
    "dlc35010r": ({"touch": (38, 39)}, {("touch", 0x38)}),                    # FT6236
    # ST7123 touch, PI4IOE5V6408 x2, ES8388, ES7210, BMI270, RX8130CE, INA226
    "m5stack-tab5": ({"touch": (31, 32)}, {("touch", address) for address in (0x55, 0x43, 0x44, 0x10, 0x40, 0x68, 0x32, 0x41)}),
    "esp32-2424s012": ({"touch": (4, 5)}, {("touch", 0x15)}),                 # CST816, a one-port C3
    "esp32-4848s040c": ({"touch": (19, 45)}, {("touch", 0x5D)}),              # GT911
    "m5dial": ({"touch": (11, 12), "port_a": (13, 15)}, {("touch", 0x38)}),   # FT3267; the Grove port
    "nm-epd-420": ({"i2c": (39, 38)}, {("i2c", 0x38), ("i2c", 0x18)}),        # AHT20; ES8311
    "trmnl-og-75": ({}, set()),
    # GT911, TCA9554, AXP2101, PCF85063, QMI8658, ES8311, ES7210
    "waveshare-esp32-s3-smart-86-box": ({"touch": (47, 48)}, {("touch", address) for address in (0x5D, 0x20, 0x34, 0x51, 0x6B, 0x18, 0x40)}),
    "waveshare-p4-7b": ({"touch": (7, 8)}, {("touch", 0x5D)}),                # GT911
}


def i2c_refused(b):
    """The message boardgen refuses this board with, or None when it passes."""
    try:
        boardgen.check_i2c(b)
    except SystemExit as e:
        return str(e)
    return None


def check_i2c_boards():
    """Every board file passes, and declares the buses and parts the table says; the refusals fire. @req HW-48"""
    files = {p.stem for p in (ROOT / "boards").glob("*.yml")}
    check(files == set(I2C_TABLE), f"boards/ has {sorted(files ^ set(I2C_TABLE))} not in test_boards.py's I2C_TABLE")
    boards = {}
    for p in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(p.read_text())
        want = I2C_TABLE.get(p.stem)
        if boardgen.is_inert(b):
            check(want is None, f"{p.name}: inert, but I2C_TABLE expects buses")
            continue
        boards[b["id"]] = b
        err = i2c_refused(b)
        check(err is None, f"{p.name}: {err}")
        got = (boardgen.i2c_buses(b), {(bus, int(str(a), 0)) for _, bus, a in boardgen.i2c_parts(b)})
        check(want == got, f"{p.name}: I2C buses and parts are {got}, I2C_TABLE says {want}")

    def refused(board, edit, *words):
        b = copy.deepcopy(boards[board])
        edit(b)
        err = i2c_refused(b)
        check(err is not None and all(w in err for w in words), f"{board}: expected a refusal naming {words}, got {err!r}")

    aht = {"name": "climate", "chip": "AHT20", "bus": "touch", "addr": "0x38", "measures": ["temperature_c"],
           "driver": "aht20", "power": {"gpio": 40, "level": "high"}}
    for board, ctl in (("dlc35010r", "FT6236"), ("m5dial", "FT3267")):
        refused(board, lambda b: b.setdefault("sensors", []).append(aht), ctl, "AHT20", "0x38", "second bus", "address")
    second = {"i2c": {"sda": 41, "scl": 42}}
    sensor_on_second = copy.deepcopy(boards["dlc35010r"])
    sensor_on_second["buses"].update(second)
    sensor_on_second["sensors"] = [dict(aht, bus="i2c")]
    check(i2c_refused(sensor_on_second) is None, "dlc35010r: an AHT20 on a second bus must pass (S3 has two ports)")
    one_port = copy.deepcopy(boards["esp32-2424s012"])
    one_port["sensors"] = [dict(aht)]   # sharing the touch bus: CST816 0x15, AHT20 0x38
    check(i2c_refused(one_port) is None, "esp32-2424s012: a sensor on the touch bus must pass on a one-port C3")
    check(boardgen.parts_text(one_port, in_firmware=True) == "aht20:touch:0x38:-:40:1",
          "esp32-2424s012: a sensor on the touch bus reaches board_keys.h on the touch pair")
    refused("esp32-2424s012", lambda b: b["buses"].update(second), "ESP32-C3", "1", "port")
    refused("waveshare-p4-7b", lambda b: b["buses"].update(second, i2c2={"sda": 43, "scl": 44}), "ESP32-P4", "2", "port")
    refused("nm-epd-420", lambda b: b["sensors"][0].update(bus="nope"), "nope")
    refused("nm-epd-420", lambda b: b["buses"].update(other={"sda": 38, "scl": 41}), "share a pin")
    refused("nm-epd-420", lambda b: b["sensors"][0].update(addr="0x18"), "sensor AHT20", "codec", "0x18")
    epd = boardgen.parts_text(boards["nm-epd-420"], in_firmware=True)
    check(epd == "aht20:39.38:0x38:-:40:1", f"nm-epd-420: its AHT20 reaches board_keys.h on its own bus with its rail, got {epd!r}")
    check("aht20" not in boardgen.parts_text(boards["nm-epd-420"]), "nm-epd-420: no composed line names the AHT20 yet")
    check_plugin_ports(boards)


def check_plugin_ports(boards):
    """What a board hands plugins, and the refusals that keep the panel's own buses its own. @req HW-58"""
    def ports_refused(board, edit, *words):
        edited = copy.deepcopy(boards[board])
        edit(edited)
        try:
            boardgen.plugin_ports(edited)
            refusal = None
        except SystemExit as exit_reason:
            refusal = str(exit_reason)
        check(refusal is not None and all(word in refusal for word in words),
              f"{board}: expected a refusal naming {words}, got {refusal!r}")

    check(boardgen.plugin_ports(boards["m5dial"]) == [("i2c", 0, 13, 15, [])], "m5dial: Port A is plugin I2C bus 0")
    check(boardgen.plugin_ports(boards["dis03024h"]) == [("i2c", 0, 22, 21, []), ("uart", 0, 17, 16, [])],
          "dis03024h: the Crowtail I2C and UART1 header are exposed")
    check(boardgen.plugin_ports(boards["nm-epd-420"]) == [], "nm-epd-420 exposes nothing")
    def touch_bus(board):
        board["buses"].update(touch_twin={"sda": 11, "scl": 12, "plugins": True})
    ports_refused("m5dial", touch_bus, "touch FT3267", "shareable")
    shared = copy.deepcopy(boards["m5dial"])
    del shared["buses"]["port_a"]
    touch_bus(shared)
    shared["buses"]["touch_twin"]["shareable"] = True
    check(boardgen.plugin_ports(shared) == [("i2c", 0, 11, 12, [0x38])],
          "m5dial: a shareable touch bus is exposed with the touch address reserved")
    epd = copy.deepcopy(boards["nm-epd-420"])
    epd["buses"]["i2c"]["plugins"] = True
    check(boardgen.plugin_ports(epd) == [("i2c", 0, 39, 38, [0x18, 0x38])],
          "nm-epd-420: its sensor and codec addresses are reserved on an exposed bus")
    ports_refused("esp32-2424s012", lambda board: board["buses"]["uart"].update(plugins=True), "[20, 21]", "console")
    allowed = copy.deepcopy(boards["esp32-2424s012"])
    allowed["buses"]["uart"].update(plugins=True, console="allow")
    check(boardgen.plugin_ports(allowed) == [("uart", 0, 21, 20, [])], "esp32-2424s012: `console: allow` exposes it")
    two = copy.deepcopy(boards["dis03024h"])
    two["buses"].update(uart2={"tx": 25, "rx": 32, "plugins": True})
    check(boardgen.plugin_ports(two)[-2:] == [("uart", 0, 17, 16, []), ("uart", 1, 25, 32, [])],
          "dis03024h: a second UART is plugin port 1, as an ESP32 has two besides the console")
    ports_refused("dis03024h", lambda board: board["buses"].update(uart2={"tx": 25, "rx": 32, "plugins": True},
                                                                   uart3={"tx": 26, "rx": 33, "plugins": True}), "has 2")
    ports_refused("dis03024h", lambda board: board["buses"]["sd"].update(plugins=True), "neither")
    header = boardgen.ports_header([boards["m5dial"]])
    check('{"m5dial", \'i\', 0, 13, 15, 0, {0}},' in header, f"m5dial: board_ports.h row changed: {header}")


def check_rgb_nvs():
    """An rgb board's NVS carries its timing and guards, keyed as nvsimage.js keys them. @req HW-40"""
    crow = yaml.safe_load((ROOT / "boards" / "dis08070h.yml").read_text())
    nvs = {k: v for k, _, v in boardnvs.rows(crow)}
    check(nvs["bus"] == 3 and nvs["rpclk"] == 15000000 and nvs["rhpw"] == 48 and nvs["rvbp"] == 13
          and nvs["rhsl"] == 0 and nvs["rpn"] == 1 and nvs["rrst"] == 1 and nvs["rbb"] == 4 and nvs["ics"] == -1,
          f"boardnvs: dis08070h should carry its rgb timing and DMA guards, got {nvs}")


def check_touch_int_nvs():
    """A GT911's INT and address reach NVS beside its reset pin, as panel_config.c reads them. @req HW-64"""
    b = {"id": "t", "panel": {"interface": "spi", "controller": "ST7789", "width": 240, "height": 240,
                              "pins": {"sck": 1, "mosi": 2, "cs": 3, "dc": 4}},
         "touch": {"controller": "GT911", "addr": "0x14", "pins": {"sda": 5, "scl": 6, "int": 7, "rst": 8}}}
    nvs = {k: v for k, _, v in boardnvs.rows(b)}
    check((nvs["trst"], nvs["tirq"], nvs["tadr"]) == (8, 7, 0x14), f"boardnvs: GT911 rst/int/addr, got {nvs}")
    b["touch"] = {"controller": "GT911", "pins": {"sda": 5, "scl": 6, "int": "none", "rst": "none"}}
    nvs = {k: v for k, _, v in boardnvs.rows(b)}
    check((nvs["trst"], nvs["tirq"], nvs["tadr"]) == (-1, -1, 0), f"boardnvs: no INT, no address, got {nvs}")


# @req HW-149 @req HW-88
def check_nvs_from_schema():
    """The NVS rows come from the line the composer writes, by the schema's nvs column: the Tab5 and a Waveshare P4 store
    their SDIO pins and size, a board without a coprocessor is reported as lacking sdio, and an unknown key is a named error."""
    tab5 = yaml.safe_load((ROOT / "boards" / "m5stack-tab5.yml").read_text())
    for board_id in ("m5stack-tab5", "waveshare-p4-7b"):
        board = yaml.safe_load((ROOT / "boards" / f"{board_id}.yml").read_text())
        stored = {key: value for key, _, value in boardnvs.rows(board)}
        pins = [board["coprocessor"]["pins"][line] for line in boardgen.SDIO_LINES]
        check([stored[f"sdio{line}"] for line in range(7)] == pins, f"boardnvs: {board_id} should store its SDIO pins {pins}")
        area = boardgen.whole_millimetres(board["panel"])
        check(stored["dmm"] > 0 and (area == (0, 0) or (stored["wmm"], stored["hmm"]) == area),
              f"boardnvs: {board_id} should store its size, got {stored['wmm']}x{stored['hmm']} dmm {stored['dmm']}")
    bare = copy.deepcopy(tab5)
    del bare["coprocessor"]
    check("sdio" in [lack["field"] for lack in boardnvs.compose(bare)["lacks"]], "boardnvs: a DSI board without a coprocessor should be reported as lacking sdio")
    try:
        boardnvs.line_rows(boardnvs.compose(tab5)["line"] + " bogus=1")
        check(False, "boardnvs: a key the schema lacks should be refused")
    except SystemExit as refusal:
        check("bogus" in str(refusal), f"boardnvs: the refusal should name the key, got {refusal}")
    import boardsite
    page = boardsite.nvsimage_source()
    check("require(" not in page and '"key":"sdio"' in page, "the page's nvsimage.js should carry the schema rows, not require them")


def live_boards():
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text())
        if b and b.get("id"):
            yield b


# @req HW-1. A board on file whose touch bus the probe never scans can only be
# found by its pins, and a board on native-USB pins cannot be found that way.
def check_touch_scanned():
    src = (ROOT / "probe" / "main" / "probe_main.c").read_text()
    table = src[src.index("I2C_CANDIDATES[] = {"):]
    table = table[:table.index("};")]
    pairs = {(int(a), int(b)) for a, b in re.findall(r"\{(\d+),\s*(\d+)\}", table)}
    for b in live_boards():
        t = b.get("touch") or {}
        tp = t.get("pins") or {}
        if t.get("bus") == "i2c" and isinstance(tp.get("sda"), int) and isinstance(tp.get("scl"), int):
            check((tp["sda"], tp["scl"]) in pairs,
                  f"{b['id']}: touch bus sda {tp['sda']} scl {tp['scl']} is not in "
                  f"probe_main.c's I2C_CANDIDATES, so the probe never looks there")


# HW-42: a board's keys carry roles, from a table the panel's key schemes follow (lumilang/SPEC.md 12 Keys).
KEY_ROLE_SETS = [("scan",), ("step", "act"), ("prev", "next", "act"), ("prev", "next", "act", "back"),
                 ("up", "down", "left", "right", "act"), ("up", "down", "left", "right", "act", "back"),
                 ("system",)]
ENCODER_ROLE_SETS = [("act",), ("act", "back")]
# What each board says today, so a role change is a visible edit (the GPIOs stay in the board files).
KEY_BOARDS = {"nm-epd-420": [("button_user", "step"), ("button_boot", "act")],
              "trmnl-og-75": [("button_1", "prev"), ("button_2", "next"), ("button_3", "act")],
              "m5dial": [("button", "act")],
              "esp32-2424s012": [("button_boot", "system")]}


def _check_key_pins(bid, buses, keys, roles):
    pins = [k.get("pin") for k in keys]
    check(len(set(pins)) == len(pins), f"{bid}: a key pin is listed twice: {pins}")
    for k in keys:
        g = buses.get(k.get("pin"))
        check(type(g) is int and 0 <= g <= 48,
              f"{bid}: key pin {k.get('pin')!r} is not a native GPIO 0-48 in buses ({g!r})")
    enc = buses.get("encoder")
    if enc:
        check(isinstance(enc, dict) and type(enc.get("a")) is int and type(enc.get("b")) is int,
              f"{bid}: buses.encoder needs integer a and b")
        check(roles in ENCODER_ROLE_SETS, f"{bid}: roles {roles} beside an encoder must be act, or act and back")
    else:
        check(roles in KEY_ROLE_SETS, f"{bid}: roles {roles} are not one of {KEY_ROLE_SETS}")


def check_keys():
    for b in live_boards():
        bid, keys = b["id"], b.get("keys") or []
        if bid in KEY_BOARDS:
            check([(k.get("pin"), k.get("role")) for k in keys] == KEY_BOARDS[bid],
                  f"{bid}: keys are {keys}, expected {KEY_BOARDS[bid]}")
        else:
            check(not keys, f"{bid}: declares keys {keys}, which no source documents here")
        roles = tuple(k.get("role") for k in keys)
        if keys:
            _check_key_pins(bid, b.get("buses") or {}, keys, roles)
        if roles == ("scan",):
            check(not b.get("touch"), f"{bid}: `scan` is for a board without touch")
        if roles == ("system",):
            check(bool(b.get("touch")), f"{bid}: `system` is for a board with touch")


def check_keys_line():
    """@req HW-42: the page's small reader and boardgen read `keys:` alike, and the line carries them in role order."""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    import boardsite
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text()) or {}
        if not b.get("id"):
            continue
        gpios = boardgen.key_gpios(b)
        want = [f"keys={','.join(map(str, gpios))}"] if gpios else []
        check(boardsite.keys_field(boardsite.read_board(path)) == want, f"{path.name}: the setup line's keys are {want} in boardgen, not on the page")
        knob = boardgen.knob_fields(b)
        check(boardsite.knob_setup(boardsite.read_board(path)) == ([f"knob={','.join(map(str, knob))}"] if knob else []), f"{path.name}: the setup line's knob is {knob} in boardgen, not on the page")
    for broken in ({"a": 41}, {"a": 41, "b": 41}, {"a": 41, "b": 40, "edges_per_click": 3}):
        try:
            check(False, f"boardgen: an encoder {broken} should be refused, got {boardgen.knob_fields({'id': 'x', 'buses': {'encoder': broken}})}")
        except SystemExit:
            pass
    check(boardgen.key_gpios(yaml.safe_load((ROOT / "boards" / "nm-epd-420.yml").read_text())) == [45, 0], "nm-epd-420: keys are USER 45, BOOT 0")
    header = boardgen.keys_header([yaml.safe_load((ROOT / "boards" / name).read_text()) for name in ("nm-epd-420.yml", "m5dial.yml")])
    check('{"nm-epd-420", {45, 0, -1, -1, -1, -1}, {-1, -1, -1}},' in header and '{"m5dial", {42, -1, -1, -1, -1, -1}, {41, 40, 4}},' in header,
          f"board_keys.h: nm-epd-420 carries its two keys, the M5Dial its press and its knob: {header}")
    header = boardgen.keys_header([yaml.safe_load((ROOT / "boards" / name).read_text()) for name in ("m5stack-tab5.yml", "m5dial.yml")])
    check('{"m5stack-tab5", "bmi270:touch:0x68:-,rx8130:touch:0x32:-,ina226:touch:0x41:-:5000:-1:2"},' in header and '{"m5dial", "' not in header,
          f"board_keys.h: the Tab5 carries its part= text for a configuration stored without one, a board with no part none: {header}")
    check_clock_rows()


def stated_clock(doc):
    """What an rgb board file says its pixel clock is, as text; "" for another bus or none stated."""
    panel = doc.get("panel") or {}
    return str((panel.get("timing") or {}).get("pclk_hz") or "") if panel.get("interface") == "rgb" else ""


def clock_table_faults(header, want):
    """What is wrong with BOARD_CLOCKS in `header` against `want` (id: hertz): its rows, and the `{0, 0}` end display_options.c's lookup stops at."""
    table = header.split("BOARD_CLOCKS[]")[1]
    rows = {board: clock for board, clock, _ in re.findall(r'\{"([^"]+)", (\d+), (\d+)\},', table)}
    faults = [] if rows == want else [f"rows {rows}, not {want}"]
    return faults + ([] if re.search(r"\{0, 0, 0\},\s*\};", table) else ["no {0, 0, 0} end, so the lookup reads past the table"])


def check_clock_minimum():
    """@req HW-197: a stated minimum reaches BOARD_CLOCKS with the clock; one with no source, above the clock or not a number is refused by name."""
    timing = {"pclk_hz": 16000000, "pclk_min_hz": 12000000, "pclk_min_source": "datasheet v1.2 p. 40, DCLK minimum"}
    stated = {"id": "bench-min", "panel": {"interface": "rgb", "timing": timing}}
    check('{"bench-min", 16000000, 12000000},' in boardgen.keys_header([stated]), "board_keys.h: a stated minimum is carried beside the board's clock")
    check('{"bench-min", 16000000, 0},' in boardgen.keys_header([{**stated, "panel": {"interface": "rgb", "timing": {"pclk_hz": 16000000}}}]),
          "board_keys.h: a board that states none carries 0")
    for what, change in (("with no source", {"pclk_min_source": ""}), ("above the clock", {"pclk_min_hz": 20000000}), ("as text", {"pclk_min_hz": "12M"})):
        try:
            boardgen.keys_header([{**stated, "panel": {"interface": "rgb", "timing": {**timing, **change}}}])
            check(False, f"boardgen: a minimum {what} should be refused")
        except SystemExit as refusal:
            check("pclk_min" in str(refusal), f"boardgen: a minimum {what} is refused naming the key, got {refusal}")
    for path in sorted((ROOT / "boards").glob("*.yml")):
        doc = yaml.safe_load(path.read_text())
        timing = ((doc or {}).get("panel") or {}).get("timing") or {}
        check("pclk_min_hz" not in timing or timing.get("pclk_min_source"), f"{path.name}: a pclk_min_hz states its pclk_min_source")


def check_clock_rows():
    """@req UI-119: board_keys.h carries each rgb board file's `timing.pclk_hz` by id, no other board's, and the `{0, 0}` end the lookup stops at."""
    docs = [yaml.safe_load(path.read_text()) for path in sorted((ROOT / "boards").glob("*.yml"))]
    docs = [doc for doc in docs if doc and doc.get("id")]
    want = {doc["id"]: stated_clock(doc) for doc in docs if stated_clock(doc)}
    header = boardgen.keys_header(docs)
    check(not clock_table_faults(header, want) and bool(want), f"board_keys.h: the rgb boards' own clocks {want}: {clock_table_faults(header, want)}")
    check(clock_table_faults("".join(header.rsplit("    {0, 0, 0},\n", 1)), want), "board_keys.h: the check can fail, a table cut short of its {0, 0, 0} end is named")
    clock = next(iter(want.values()))
    check(clock_table_faults(header.replace(f'", {clock}, ', f'", {int(clock) + 1}, ', 1), want), "board_keys.h: the check can fail, a wrong clock is named")
    odd = [{"id": "bench-no-clock", "panel": {"interface": "rgb"}}, {"id": "bench-text-clock", "panel": {"interface": "rgb", "timing": {"pclk_hz": "16M"}}},
           {"id": "bench-spi-clock", "panel": {"interface": "spi", "timing": {"pclk_hz": 16000000}}}, {"id": "bench-no-panel"}]
    check_clock_minimum()
    check(not clock_table_faults(boardgen.keys_header(docs + odd), want),
          "board_keys.h: an rgb file with no clock or a text one, another bus with one, and a file with no panel get no row")


# @req HW-31 @req HW-89 @req HW-201. An ST7701 scans nothing without its init, so its board file has to name the bus:
# GPIOs, `init_spi: expander` and the io_expander's three lcd_init_* pins, or a mix (`init_spi: {sck, mosi}` beside
# io_expander.lcd_init_cs), which only an image class that sets CONFIG_BOARD_IO_ST7701_MIXED_BUS drives.
def init_bus_lines(board):
    """(GPIO lines, expander lines) of an ST7701 board's init bus as cs, sck, mosi; None where a line is on neither or both."""
    spi = ((board.get("panel") or {}).get("pins") or {}).get("init_spi") or {}
    expander = board.get("io_expander") or {}
    on_expander = [isinstance(expander.get(f"lcd_init_{line}"), int) for line in ("cs", "sck", "sda")]
    gpios = spi if isinstance(spi, dict) else {}
    on_gpio = [spi != "expander" and isinstance(gpios.get(line), int) for line in ("cs", "sck", "mosi")]
    if any(gpio == wired for gpio, wired in zip(on_gpio, on_expander)):
        return None
    return [line for line in range(3) if on_gpio[line]], [line for line in range(3) if on_expander[line]]


def check_init_bus(b):
    p = b.get("panel") or {}
    if p.get("interface") == "rgb" and str(p.get("controller", "")).upper().startswith("ST7701"):
        lines = init_bus_lines(b)
        check(lines is not None,
              f"{b['id']}: an ST7701 board needs panel.pins.init_spi {{cs, sck, mosi}}, init_spi: expander and "
              f"io_expander.lcd_init_cs, _sck, _sda, or each line in exactly one of the two")
        if lines and lines[0] and lines[1]:
            check(class_sets(b, "CONFIG_BOARD_IO_ST7701_MIXED_BUS"),
                  f"{b['id']}: its init bus mixes expander lines and GPIOs, but image class {(b.get('mcu') or {}).get('image_class')} "
                  f"does not set CONFIG_BOARD_IO_ST7701_MIXED_BUS=y")


def check_init_bus_forms():
    """@req HW-201: the three forms pass, a line on neither or on both fails, and a mix needs its class's flag."""
    def board(spi, expander, image="esp32s3-4mb"):
        return {"id": "bench-init", "panel": {"interface": "rgb", "controller": "ST7701S", "pins": {"init_spi": spi}},
                "io_expander": expander, "mcu": {"image_class": image}}
    mixed = board({"sck": 41, "mosi": 48}, {"lcd_init_cs": 4})
    check(init_bus_lines(mixed) == ([1, 2], [0]), f"a mixed bus reads as GPIO sck, mosi and expander cs: {init_bus_lines(mixed)}")
    check(init_bus_lines(board({"cs": 1, "sck": 2, "mosi": 3}, {})) == ([0, 1, 2], []), "an all-GPIO bus is read")
    check(init_bus_lines(board("expander", {"lcd_init_cs": 0, "lcd_init_sck": 2, "lcd_init_sda": 1})) == ([], [0, 1, 2]),
          "an all-expander bus is read")
    check(init_bus_lines(board({"sck": 41}, {"lcd_init_cs": 4})) is None, "a mosi on neither is caught")
    check(init_bus_lines(board({"cs": 5, "sck": 41, "mosi": 48}, {"lcd_init_cs": 4})) is None, "a cs on both is caught")
    check(class_sets(mixed, "CONFIG_BOARD_IO_ST7701_MIXED_BUS"), "the class carrying the SenseCAP Indicator sets the flag")
    check(not class_sets(board({}, {}, "esp32s3"), "CONFIG_BOARD_IO_ST7701_MIXED_BUS"), "the flag reaches no other class")


# @req HW-46. A colour e-paper names its inks; only an SSD1683 has the colour plane driver; a colour mode that is
# the board's default must be confirmed, and every declared variant says whether it is.
def color_mode_problem(b):
    p = b.get("panel") or {}
    mode = p.get("color_mode", "bw")
    variants = p.get("color_variants") or {}
    if mode not in boardgen.COLOR_MODES:
        return f"{b['id']}: color_mode {mode!r} is not one of {boardgen.COLOR_MODES}"
    for m, v in variants.items():
        if m not in boardgen.COLOR_MODES or m == "bw":
            return f"{b['id']}: color_variants names {m!r}, not bwr or bwy"
        if (v or {}).get("status") not in boardgen.VARIANT_STATUS:
            return f"{b['id']}: color variant {m} needs status {boardgen.VARIANT_STATUS}"
    if (mode != "bw" or variants) and p.get("controller") != "SSD1683":
        return f"{b['id']}: a colour mode needs controller SSD1683, the only colour driver"
    if mode != "bw" and (variants.get(mode) or {}).get("status") != "confirmed":
        return f"{b['id']}: default color_mode {mode} is not confirmed on glass; declare it under color_variants instead"
    return None


def check_color_modes():
    for b in live_boards():
        problem = color_mode_problem(b)
        check(problem is None, problem)
        for m, v in ((b.get("panel") or {}).get("color_variants") or {}).items():
            print(f"colour variant: {b['id']} {m} is {v.get('status')}")
    ok = {"id": "t", "panel": {"controller": "SSD1683", "color_variants": {"bwy": {"status": "unconfirmed"}}}}
    check(color_mode_problem(ok) is None, "a declared unconfirmed bwy variant is refused")
    for bad, why in (
        ({"controller": "UC8179", "color_variants": {"bwr": {"status": "unconfirmed"}}}, "a UC8179 colour variant"),
        ({"controller": "SSD1683", "color_mode": "tri_color"}, "an unknown color_mode"),
        ({"controller": "SSD1683", "color_mode": "bwr"}, "an unconfirmed colour default"),
        ({"controller": "SSD1683", "color_variants": {"bwr": {}}}, "a variant with no status"),
    ):
        check(color_mode_problem({"id": "t", "panel": bad}), f"{why} is accepted: the check cannot fail")
    check(boardgen.variant_of(ok["panel"]) == "bwy", "a declared variant is not handed to the firmware")
    check(boardgen.controller_of(ok["panel"]) == "SSD1683", "a bw board's controller string changed")


# @req HW-207 @req HW-274. Four greys are a UC8179 register-LUT waveform behind CONFIG_BOARD_IO_EPD_GREY4: a board that states them
# names that controller, and its image class or the experimental images it is then offered turn the switch on.
def grey_levels_problem(board, fragments_text):
    panel = board.get("panel") or {}
    if "grey_levels" not in panel:
        return None
    if panel["grey_levels"] != 4:
        return f"{board['id']}: panel.grey_levels is {panel['grey_levels']!r}; 4 is the only level count a driver draws"
    if panel.get("controller") != "UC8179":
        return f"{board['id']}: panel.grey_levels needs controller UC8179, the only grey driver"
    if "CONFIG_BOARD_IO_EPD_GREY4=y" not in fragments_text.splitlines():
        return f"{board['id']}: states four greys, but neither its image class nor the experimental images set CONFIG_BOARD_IO_EPD_GREY4=y"
    return None


def class_fragments_text(board):
    image = (board.get("mcu") or {}).get("image_class")
    paths = [ROOT / "panel" / name for name in (f"sdkconfig.defaults.{image}", f"sdkconfig.{image}", "sdkconfig.experimental")]
    return "\n".join(path.read_text() for path in paths if path.is_file())


def check_grey_levels():
    for board in live_boards():
        problem = grey_levels_problem(board, class_fragments_text(board))
        check(problem is None, problem)
    good = {"id": "t", "panel": {"controller": "UC8179", "grey_levels": 4}}
    check(grey_levels_problem(good, "CONFIG_BOARD_IO_EPD_GREY4=y") is None, "a UC8179 with four greys in an image that carries them is refused")
    for bad, fragments, why in (
        ({"controller": "UC8179", "grey_levels": 16}, "CONFIG_BOARD_IO_EPD_GREY4=y", "sixteen greys"),
        ({"controller": "SSD1683", "grey_levels": 4}, "CONFIG_BOARD_IO_EPD_GREY4=y", "greys on an SSD1683"),
        ({"controller": "UC8179", "grey_levels": 4}, "# CONFIG_BOARD_IO_EPD_GREY4 is not set", "an image without the switch"),
    ):
        check(grey_levels_problem({"id": "t", "panel": bad}, fragments), f"{why} is accepted: the check cannot fail")


# @req HW-94 - a board file names the image it takes, and it is the one its chip, flash and PSRAM give.
def check_image_classes():
    for board in live_boards():
        named, derived = (board.get("mcu") or {}).get("image_class"), boardgen.image_class(board)
        check(named == derived, f"{board['id']}: mcu.image_class is {named}, its chip, flash and PSRAM give {derived}")


def check_board_buses():
    check_image_classes()
    check_touch_scanned()
    check_sensors_and_peripherals()
    check_i2c_boards()
    check_rgb_nvs()
    check_touch_int_nvs()
    check_color_modes()
    check_grey_levels()
    check_init_bus_forms()
    for b in live_boards():
        check_init_bus(b)


# @req HW-114
def check_display_sources():
    """@req HW-199: every offered board's display and touch settings are cited, and a removed citation is caught."""
    found = display_sources.all_gaps()
    for problem in display_sources.problems(found):
        check(False, f"display sources: {problem}")
    planted = dict(found, m5dial=sorted(set(found.get("m5dial", [])) | {"panel.invert"}))
    check(any("m5dial: panel.invert has no cited source" in line for line in display_sources.problems(planted)),
          "display sources: a board whose invert lost its citation passes")
    board = {"panel": {"tech": "tft", "interface": "spi"}, "provenance": {"panel.invert": "https://github.com/acme/board/blob/main/a.c#L3",
                                                                          "panel.rgb_order": "https://github.com/acme/board/blob/" + "0" * 40 + "/a.c#L4"}}
    missing = display_sources.gaps(board)
    check("panel.invert" in missing and "panel.rgb_order" not in missing, "display sources: an unpinned GitHub URL cites, or a pinned one does not")


def check_documents():
    for problem in board_documents.problems():
        check(False, f"documents: {problem}")
    good = {"kind": "schematic", "url": "https://github.com/acme/board/blob/" + "0" * 40 + "/sch.pdf", "retrieved": "2026-10-16",
            "verified": True, "licence": "link only", "source_class": "vendor_repo", "match": "exact"}
    check(not board_documents.item_problems("good", good), "documents: a well-formed link is refused")
    for key, value in (("url", "https://github.com/acme/board/blob/main/sch.pdf"), ("licence", "CC-BY"), ("kind", "photo"),
                       ("retrieved", "16.10.2026"), ("verified", False)):
        check(board_documents.item_problems("bad", dict(good, **{key: value})), f"documents: a link with {key} {value!r} passes")
    # @req HW-156
    stored = {"path": "boards/acme/acme-one/schematics/one.pdf", "kind": "schematic", "sha256": "0" * 64,
              "source_url": "https://example.com/one.pdf", "retrieved": "2026-10-19"}
    check(not board_documents.stored_list_problems("good", [stored]), "specs: a well-formed link is refused")
    for key, value in (("path", "loose/one.pdf"), ("path", "boards/acme/acme-one/schematics/../x.pdf"), ("path", "boards/acme/acme-one/other/x.pdf"),
                       ("kind", "photo"), ("sha256", "abc"), ("retrieved", "19.10.2026"), ("source_url", "http://example.com/x"), ("note", "x")):
        check(board_documents.stored_list_problems("bad", [dict(stored, **{key: value})]), f"specs: a link with {key} {value!r} passes")
    check(board_documents.stored_list_problems("twice", [stored, stored]), "specs: a path listed twice passes")


# @req HW-145
def check_board_bundle():
    bundle = boardview.bundle()
    for problem in boardview.bundle_problems(bundle):
        check(False, f"bundle: {problem}")
    by_id = {each["id"]: each for each in bundle["boards"]}
    for board in board_file_ids():
        check(board in by_id, f"bundle: board file {board} has no record")
    # Unknown stays null in the flat view and a stated none keeps its form, for every record and fact.
    for each in bundle["boards"]:
        for name, value in boardview.view(each).items():
            check((value is None) == (each["facts"][name]["state"] == "unknown"), f"bundle: {each['id']}.{name} turns unknown into a value or a value into null")
    # One physical board is one record: its reference rows are aliases and its revisions are listed, never separate boards.
    tab5 = by_id.get("m5stack-tab5", {})
    check(sorted(tab5.get("aliases", [])) == ["m5stack_tab5", "m5stack_tab5_v2"], "bundle: the Tab5 is not one record with its two reference ids as aliases")
    check(len(tab5.get("revisions", [])) == 3 and not {"m5stack_tab5", "m5stack_tab5_v2"} & set(by_id), "bundle: the Tab5 does not have 3 revisions in one record")
    for each in bundle["boards"]:
        rows = set(each["layers"]["reference"])
        for revision in each["revisions"]:
            check(not revision["reference"] or revision["reference"] in rows, f"bundle: {each['id']} revision {revision['id']} links a reference row the record does not merge")
    # A check that cannot fail proves nothing: break a copy of the bundle three ways.
    broken = copy.deepcopy(bundle)
    unknown = next(fact for each in broken["boards"] for fact in each["facts"].values() if fact["state"] == "unknown")
    unknown["value"] = 0
    broken["boards"][0]["overrides"] = [{"field": "chip", "value": "x", "source": "s"}]
    broken["boards"][1]["aliases"] = [*broken["boards"][1]["aliases"], broken["boards"][2]["id"]]
    check(len(boardview.bundle_problems(broken)) >= 3, "bundle: the checks do not refuse an unknown turned into 0, an override without a reason and a name on two boards")


# @req HW-173 @req PWR-9. The wake-source rules: the cases panel/test/wake_vectors.json holds (the C core runs the same ones), the C
# enums and action table the Python rules restate, and a planted failure for each numbered rule of boards/README.md.
WAKE_VECTORS = ROOT / "panel" / "test" / "wake_vectors.json"


def wake_header_enum(text, type_name, prefix):
    body = re.search(r"typedef enum \{(.*?)\} " + type_name + ";", text, re.S).group(1)
    return tuple(name.lower() for name in re.findall(prefix + r"([A-Z0-9_]+)", body) if name != "COUNT")


def check_wake_matches_core():
    header = (ROOT / "panel" / "main" / "wake_source.h").read_text()
    source = (ROOT / "panel" / "main" / "wake_source.c").read_text()
    for type_name, prefix, names in (("sleep_mode_t", "SLEEP_MODE_", boardgen.WAKE_MODES), ("wake_class_t", "WAKE_CLASS_", boardgen.WAKE_CLASSES),
                                     ("wake_action_t", "WAKE_ACTION_", boardgen.WAKE_ACTIONS), ("wake_level_t", "WAKE_LEVEL_", boardgen.WAKE_LEVELS),
                                     ("wake_pull_t", "WAKE_PULL_", boardgen.WAKE_PULLS), ("wake_status_t", "WAKE_STATUS_", boardgen.WAKE_STATUSES)):
        check(wake_header_enum(header, type_name, prefix) == names, f"wake_source.h {type_name} differs from boardgen's {names}")
    table = dict(re.findall(r"\[WAKE_CLASS_(\w+)\] = ([^\n]*?),\n", source.split("ALLOWED_ACTIONS", 1)[1].split("};", 1)[0]))
    allowed = {name.lower(): set(action.lower() for action in re.findall(r"ACTION_BIT\((\w+)\)", actions)) for name, actions in table.items()}
    check(allowed == boardgen.WAKE_ALLOWED_ACTIONS, "wake_source.c's ALLOWED_ACTIONS differs from boardgen.WAKE_ALLOWED_ACTIONS")
    check(f"#define WAKE_SOURCE_MAX {boardgen.WAKE_SOURCE_MAX}\n" in header and f"#define WAKE_PIN_MAX {boardgen.WAKE_PIN_MAX} " in header,
          "wake_source.h's source and pin limits differ from boardgen's")


def check_wake_vectors():
    data = json.loads(WAKE_VECTORS.read_text())
    for vector in data["vectors"]:
        registry = []
        got = [boardgen.wake_add(registry, data["targets"][vector["target"]], source) for source in vector["sources"]]
        check(got == vector["expect"], f"wake vector '{vector['name']}': {got}, wanted {vector['expect']}")
    return data["targets"]


def wake_board(**wake):
    """A synthetic board with every part the wake rules look at; a test changes one thing and expects one rule to name it."""
    return {"id": "planted", "battery": {"adc": 1},
            "buses": {"button_1": 2, "button_2": 3, "button_3": 5, "button_far": 45, "button_flash": 28, "int_line": 30, "rtc_int": 8, "i2c": {"sda": 39, "scl": 38}},
            "panel": {"pins": {"sck": 7, "mosi": 9, "busy": 4}}, "touch": {"pins": {"sda": 31, "scl": 32, "int": 30, "rst": "none"}},
            "hold": {"panel_power": {"gpio": 43, "level": "high"}}, "power_enable": [{"gpio": 44, "level": "high"}],
            "peripherals": [{"name": "rtc", "part": "PCF8563", "int": "rtc_int"}, {"name": "microphone", "part": "PDM"}],
            "wake": {"sleep_modes": {"display_off": {}, "light": {}, "deep": {}}, "sources": [], **wake}}


def key(name, pin, modes, **more):
    return {"id": name, "class": "gpio", "pin": pin, "level": "low", "pull": "up", "modes": modes, "action": "consume_press", **more}


def wake_problems(target, board):
    return boardgen.wake_sources_of(board, target)[1]


def check_planted_wake_rules(target):
    """Each rule of boards/README.md's wake section refuses a file that breaks it, naming the rule; the unbroken file is clean."""
    check(wake_problems(target, wake_board(sources=[key("act", "button_3", ["display_off", "deep"])])) == [], "a clean wake block is refused")
    planted = [
        ("rule 1", wake_board(sleep_modes={"display_off": {}, "light": {}}, sources=[key("act", "button_3", ["deep"])])),
        ("rule 1", wake_board(sources=[{"id": "link", "class": "network", "modes": ["deep"], "action": "service_link"}])),
        ("rule 2", wake_board(sources=[key("far", "button_far", ["deep"])])),
        ("rule 3", wake_board(sources=[key("flash", "button_flash", ["light"])])),
        ("rule 4", wake_board(sources=[key("low", "button_1", ["deep"]), key("high", "button_2", ["deep"], level="high", pull="down")])),
        ("rule 5", wake_board(sources=[{"id": "move", "class": "motion", "part": "imu", "modes": ["display_off"], "action": "display_on"}])),
        ("rule 3", wake_board(sources=[{"id": "touch", "class": "touch", "part": "touch", "modes": ["light"], "action": "consume_press", "level": "low"}], sleep_modes={"display_off": {}, "light": {}})),
        ("rule 6", dict(wake_board(sleep_modes={"display_off": {}, "hibernate": {}}), battery=None)),
        ("rule 6", dict(wake_board(sleep_modes={"display_off": {}, "power_off_alarm": {}}), peripherals=[])),
        ("rule 7", dict(wake_board(sources=[{"id": "word", "class": "voice", "modes": ["display_off"], "action": "display_on", "default": "off"}]), peripherals=[])),
        ("rule 7", wake_board(sources=[{"id": "word", "class": "voice", "modes": ["display_off"], "action": "display_on"}])),
        ("rule 7", wake_board(sources=[{"id": "word", "class": "voice", "modes": ["light"], "action": "display_on", "default": "off"}])),
        ("rule 8", wake_board(sources=[key("a", "button_1", ["deep"]), key("b", "button_1", ["deep"])])),
        ("rule 8", dict(wake_board(sources=[key("a", "button_1", ["deep"])]), buses={"button_1": 7})),
        ("rule 8", dict(wake_board(sources=[key("a", "button_1", ["deep"])]), buses={"button_1": 43})),
        ("rule 8", dict(wake_board(sources=[key("a", "button_1", ["deep"])]), buses={"button_1": 39, "i2c": {"sda": 39}})),
    ]
    for rule, board in planted:
        found = wake_problems(target, board)
        check(any(rule + ":" in each for each in found), f"a planted {rule} failure is not named: {found}")
    check(any("pads that work are 0-21" in each for each in wake_problems(target, planted[2][1])), "rule 2 does not name the pads that work")
    check(wake_problems(target, wake_board(sources=[{"id": "alarm", "class": "rtc_alarm", "part": "rtc", "modes": ["light", "deep"], "action": "check_in", "level": "low"}])) == [],
          "a part with its interrupt pin on a valid pad is refused")


def check_wake_golden_board(board):
    """A curated wake block: distinct source ids, GPIO sources only on keys, and the deep sources the keys power_wake_keys armed."""
    wake, buses = board["wake"], board.get("buses") or {}
    ids = [each.get("id") for each in wake.get("sources") or []]
    check(len(ids) == len(set(ids)) and all(ids), f"{board['id']}: wake source ids {ids} are not distinct names")
    keys = {boardgen.pin(buses.get(each["pin"])) for each in board.get("keys") or []}
    sources = [each for each in wake.get("sources") or [] if each.get("class") == "gpio"]
    check({boardgen.pin(buses.get(each.get("pin"))) for each in sources} <= keys, f"{board['id']}: a wake source is on a pin that is not a key")
    highest = {"ESP32-S3": 21, "ESP32-C3": 5}.get(board["mcu"]["chip"], -1)   # power_wake_keys' rule, kept here as the oracle
    before = {gpio for gpio in keys if 0 <= gpio <= highest}
    deep = {boardgen.pin(buses.get(each.get("pin"))) for each in sources if "deep" in each.get("modes", [])}
    check(deep == before, f"{board['id']}: deep-wake pads {sorted(deep)} differ from power_wake_keys' {sorted(before)}")


def check_wake_golden_files():
    for board in live_boards():
        if board.get("wake"):
            check_wake_golden_board(board)


def check_wake():
    check_wake_matches_core()
    targets = check_wake_vectors()
    check_planted_wake_rules(targets["s3_like"])
    check_wake_golden_files()


# @req HW-181
def check_board_code():
    """A board's differences are its board file's data: nothing in today's tree is refused, and each planted file or symbol
    that selects by board is, while a fixture, a data file, the init table and a generated header are not. @req HW-181"""
    docs = [doc for doc in (yaml.safe_load(path.read_text()) for path in sorted((ROOT / "boards").glob("*.yml"))) if not boardgen.is_inert(doc)]
    check(boardgen.board_code_refusals(docs) == [], f"the tree names a board in code: {boardgen.board_code_refusals(docs)}")
    check(all((ROOT / table).is_file() for table in boardgen.BOARD_CODE_TABLES), f"a BOARD_CODE_TABLES file is gone: {boardgen.BOARD_CODE_TABLES}")
    check(boardgen.board_name_keys(next(doc for doc in docs if doc["id"] == "waveshare-p4-7b")) == {("waveshare", "p4", "7b"), ("p4", "7b")},
          "waveshare-p4-7b is named by its id and p4_7b, never by 7b alone")
    check_planted_board_code(docs)


def planted_board_code():
    """path -> (text, the words its refusal names, or None for none): files planted in a scratch tree."""
    function = "int tab5_rail(void)\n{\n    return 3;\n}\n"
    return {
        "components/board_io/board_io_tab5.c": (function, ("named after board m5stack-tab5 (tab5)", "boards/m5stack-tab5.yml")),
        "panel/main/m5dial/knob.c": ("int knob;\n", ("named after board m5dial",)),
        "panel/main/power.c": ("/* comment */\nstatic const int SMART_86_BOX_RAIL = 3;\n", ("power.c:2: SMART_86_BOX_RAIL", "smart_86_box")),
        "panel/main/touch.c": ('int hz(const char *id) { return strcmp(id, "waveshare-p4-7b") ? 0 : 400000; }\n',
                               ('selects board waveshare-p4-7b by its id "waveshare-p4-7b"',)),
        "panel/main/rail.py": ("def dis08070h_rail():\n    return 3\n", ("rail.py:1: dis08070h_rail",)),
        "panel/main/notes.c": ('/* boards/m5stack-tab5.yml, as "m5stack-tab5" */\nint tab_count;\n', None),
        "panel/test/tab5_line.h": ((ROOT / "panel" / "test" / "tab5_line.h").read_text(), None),
        "panel/test/tab5_golden.py": ('"""The Tab5\'s line."""\nLINE = "setup id=m5stack-tab5"\nROWS = [1, 2]\n', None),
        "panel/test/tab5_power.h": ("static const int TAB5_RAIL = 3;\n" + "static " + function,
                                    ("tab5_power.h: named after board m5stack-tab5 (tab5) and holds behaviour", "line 2")),
        "panel/test/m5dial_fake.py": ("import os\n", ("m5dial_fake.py", "`import os` on line 1")),
        "panel/test/test_tab5.c": (function, ("test_tab5.c", "it is a .c file")),
        "panel/test/test_rails.c": ('static void run_tab5(void) { set_id("m5stack-tab5"); }\n', None),
        "components/board_io/test/golden/tab5.trace": ("== m5stack-tab5 dsi\n", None),
        "components/board_io/board_io_init.c": ('static const int TAB5_ST7123[] = {1};\nconst char *id = "m5stack-tab5";\n', None),
        "panel/main/board_ports.h": ('static const char *ROWS[] = {"m5dial"};\n', None),
    }


def check_planted_board_code(docs):
    planted = planted_board_code()
    with tempfile.TemporaryDirectory() as scratch:
        for name, (text, _) in planted.items():
            (Path(scratch) / name).parent.mkdir(parents=True, exist_ok=True)
            (Path(scratch) / name).write_text(text)
        refusals = boardgen.board_code_refusals(docs, scratch)
        for name, (_, words) in planted.items():
            mine = [line for line in refusals if line.startswith(name + ":")]
            check(not mine if not words else len(mine) == 1 and all(word in mine[0] for word in words),
                  f"{name}: expected {'a refusal naming ' + repr(words) if words else 'none'}, got {mine}")
        check(len(refusals) == sum(1 for _, words in planted.values() if words), f"one refusal per planted violation, got {refusals}")
        try:
            boardgen.refuse_board_code(docs, scratch)
            stopped = None
        except SystemExit as refusal:
            stopped = str(refusal)
        check(stopped is not None and stopped.count("\n") == len(refusals) - 1, "generation stops naming every refusal at once")


def board_file_ids():
    return [yaml.safe_load(each.read_text())["id"] for each in sorted((ROOT / "boards").glob("*.yml")) if (yaml.safe_load(each.read_text()) or {}).get("id")]


def check_wiring_tables_name_known_boards():
    """Every board id that keys a wiring table names a board file, so a rename cannot drop a board's audio or SD wiring."""
    known = set(board_file_ids()) | {yaml.safe_load(each.read_text())["id"] for each in (ROOT / "boards/reference/boards").glob("*.yaml")}
    for table, start in (("components/board_audio/board_audio_config.c", "} BOARDS[] = {"), ("components/board_io/board_io_storage_line.c", "BOARDS[] = {")):
        text = (ROOT / table).read_text()
        body = text[text.index(start):text.index("\n};", text.index(start))]
        board_ids = re.findall(r'^\s*\{\s*"([^"]+)"', body, re.M)
        check(len(board_ids) > 0, f"{table} has board rows")
        for board_id in board_ids:
            check(board_id in known, f"{table}: board id {board_id} names a board file")


def main():
    check_board_declarations()
    check_nvs_from_schema()
    check_board_buses()
    check_physics()
    check_design_panels()
    check_documents()
    check_display_sources()
    check_board_bundle()
    check_wake()
    check_board_code()
    check_wiring_tables_name_known_boards()
    if fails:
        print(f"{len(fails)} problem(s):")
        for f in fails:
            print("  -", f)
        return 1
    print("board data ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
