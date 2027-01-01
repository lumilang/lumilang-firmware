#!/usr/bin/env python3
# @req HW-1 @req HW-173
"""
Generate the panel's board headers (board_hold.h, board_ports.h, board_keys.h) from boards/*.yml, never
committed: the panel's image build writes them through tools/firmware_headers.py (CI-42). Also holds the pin
helpers tools/boardnvs.py and tools/mksite.py read a board file with. The probe carries no board table. Before writing, it
refuses code under components/board_io and panel/ that is named after a board or selects one by id (HW-181).

A field nobody has sourced is written `unknown` in the YAML and becomes PIN_UNKNOWN (-1).
"""
import ast
import json
import os
import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
HOLD_OUT = ROOT / "panel" / "main" / "board_hold.h"
PORTS_OUT = ROOT / "panel" / "main" / "board_ports.h"
KEYS_OUT = ROOT / "panel" / "main" / "board_keys.h"
TARGETS = ROOT / "plugin" / "targets.json"

PIN_UNKNOWN = -1   # nobody has sourced it
PIN_NONE = -2      # sourced, and deliberately not wired
PIN_OFFCHIP = -3   # sourced, and not a native GPIO (behind an IO expander)

# Signals per bus type. Order matters for the data bus only.
SPI_PINS = ["sck", "mosi", "miso", "cs", "dc", "rst", "backlight", "busy"]
I80_PINS = ["wr", "rd", "dc", "cs", "rst", "backlight"]
RGB_PINS = ["de", "vsync", "hsync", "pclk", "backlight"]
DSI_PINS = ["rst", "backlight"]
QSPI_PINS = ["sck", "d0", "d1", "d2", "d3", "cs", "rst", "backlight"]   # @req HW-68
BUS_PINS = {"spi": SPI_PINS, "i80": I80_PINS, "parallel": I80_PINS, "rgb": RGB_PINS, "mipi_dsi": DSI_PINS,
            "qspi": QSPI_PINS}
TOUCH_PINS = ["sda", "scl", "int", "rst"]
BUS_FLAGS = {"plugins", "shareable", "console"}   # HW-58's words on a bus entry, not pins


def image_class(board):
    """The published image (targets.json `publish`) a board file takes: its chip's, for its PSRAM mode (the chip's
    own image's when unstated) and silicon revision (`mcu.chip_revision`, the major; the lowest when unstated), with
    the largest flash header its flash holds (4 MB when unstated). @req HW-94 @req HW-208"""
    mcu = board.get("mcu") or {}
    chip = str(mcu.get("chip", "")).lower().replace("-", "")
    targets = json.loads(TARGETS.read_text())["targets"]
    mode = "none" if mcu.get("psram_mb") == "none" else mcu.get("psram_mode")
    mode = mode or (targets.get(chip, {}).get("psram_modes") or ["none"])[0]
    flash = (mcu.get("flash_mb") if isinstance(mcu.get("flash_mb"), int) else 4) << 20   # `unknown` is no evidence
    revision = (mcu.get("chip_revision") if isinstance(mcu.get("chip_revision"), int) else 0) * 100
    fits = [(target["flash_bytes"], target["publish"] == "chip", name) for name, target in targets.items()
            if target.get("publish") and target["chip"] == chip and target["flash_bytes"] <= flash
            and mode in target["psram_modes"] and revision_fits(target, revision)]
    return max(fits)[2] if fits else None


def revision_fits(target, revision):
    """Whether a targets.json record's image boots silicon `revision` (major x 100 + minor); no `chip_revisions`, any."""
    lowest, highest = target.get("chip_revisions") or (0, 10**9)
    return lowest <= revision <= highest


def key_gpios(board):
    """@req HW-42. The GPIOs of a board's `keys:` in role-set order, for the setup line and NVS (the panel picks its
    scheme from how many there are, panel/main/keyscheme.h); an encoder's press is the first."""
    buses = board.get("buses") or {}
    return [pin(buses.get(k.get("pin"))) for k in board.get("keys") or []]


KNOB_EDGES = (1, 2, 4)   # changes of the two contacts a click; 4 unless the board says another


def knob_fields(board):
    """@req HW-42. [a, b, changes per click] of `buses.encoder`, as the setup line's knob= and NVS kn0..kn2 carry them; None
    for a board with none."""
    encoder = (board.get("buses") or {}).get("encoder")
    if not encoder:
        return None
    fields = [encoder.get("a"), encoder.get("b"), encoder.get("edges_per_click", 4)]
    if not (all(type(value) is int for value in fields) and all(0 <= gpio <= 48 for gpio in fields[:2])
            and fields[0] != fields[1] and fields[2] in KNOB_EDGES):
        raise SystemExit(f"{board.get('id')}: buses.encoder is {{a, b}} two GPIOs and edges_per_click one of {KNOB_EDGES}; got {encoder!r}")
    return fields


def pin(v):
    """A pin is an int, unknown, or none. Anything else is a board-file bug."""
    if v is None or v == "unknown":
        return PIN_UNKNOWN
    if v == "none":
        return PIN_NONE
    if isinstance(v, bool) or not isinstance(v, int):
        raise SystemExit(f"pin value must be an int or 'unknown', got {v!r}")
    if not (0 <= v <= 48):
        # Some corpus entries carry expander pins numbered past the GPIO range
        # (esp32_s3_korvo_2 has 50 and 51 behind a TCA9554). They are real
        # facts about the board and are not GPIOs, so they must never reach
        # firmware that would try to drive them.
        return PIN_UNKNOWN
    return v


def c_str(v):
    return '"%s"' % str(v).replace('\\', '\\\\').replace('"', '\\"')


COLOR_MODES = ("bw", "bwr", "bwy")   # panel.color_mode: the e-paper's inks; bw states nothing extra


VARIANT_STATUS = ("unconfirmed", "confirmed")   # panel.color_variants.<mode>.status


def variant_of(panel):
    """The tri-colour mode a board file declares beside its proven one, or "": the NVS key `epdopt`. @req HW-46"""
    return next(iter(panel.get("color_variants") or {}), "")


def controller_of(panel):
    """The controller string the panel firmware reads: a confirmed colour e-paper adds its inks, `SSD1683:bwy`. @req HW-46"""
    mode = panel.get("color_mode", "bw")
    return panel.get("controller", "unknown") + ("" if mode == "bw" else ":" + mode)


LEVELS = {"high": 1, "low": 0}
def power_enable_text(board):
    """@req HW-83: a board file's `power_enable: [{gpio, level}]` as `pwr=`'s text, "" for none. Refused unless 1-4
    distinct GPIOs 0-48 at high or low: the panel drives each from boot, so a wrong one fights its role."""
    entries = board.get("power_enable") or []
    pairs = [(entry.get("gpio"), LEVELS.get(entry.get("level"))) for entry in entries if isinstance(entry, dict)]
    gpios = [gpio for gpio, _ in pairs]
    if (not isinstance(entries, list) or len(pairs) != len(entries) or len(pairs) > 4 or len(set(gpios)) != len(gpios)
            or any(type(gpio) is not int or not 0 <= gpio <= 48 or level is None for gpio, level in pairs)):
        raise SystemExit(f"{board.get('id')}: power_enable is 1-4 {{gpio: 0-48, level: high|low}}, each GPIO once; "
                         f"got {entries!r}")
    return ",".join(f"{gpio}:{level}" for gpio, level in pairs)


def relay_entries(board):
    """[(text, [GPIO])] of the relays that state a level and belong to every SKU variant. @req HW-172"""
    return [(f"relay:{relay['gpio']}:{LEVELS[relay['active']]}", [relay["gpio"]]) for relay in board.get("relays") or []
            if isinstance(relay, dict) and "variants" not in relay and relay.get("active") in LEVELS
            and type(relay.get("gpio")) is int and relay["gpio"] >= 0]


def led_entries(board):
    """[(text, [r, g, b])] of the discrete RGB LED when its three GPIOs and level are stated. @req HW-172"""
    leds = [led for led in board.get("leds") or [] if isinstance(led, dict) and led.get("kind") == "rgb" and led.get("active") in LEVELS]
    pins = [[led.get(colour) for colour in "rgb"] for led in leds]
    return [("rgb:" + ":".join(map(str, rgb)) + f":{LEVELS[led['active']]}", rgb) for led, rgb in zip(leds, pins)
            if all(type(pin) is int and pin >= 0 for pin in rgb)]


def outputs_text(board):
    """@req HW-172: a board file's relays and discrete RGB LED as `out=`'s text, "" for none. A level nobody stated is never
    guessed, an unconnected pin (-1) is no LED, and a relay that only some SKU variants carry waits for the setup page to
    choose the variant. The boot word is never emitted: the panel's default is off, and `on` or `restore` is the owner's choice."""
    entries = relay_entries(board) + led_entries(board)
    pins = [pin for _, gpios in entries for pin in gpios]
    if sum(text.startswith("rgb") for text, _ in entries) > 1 or len(entries) > 4 or len(set(pins)) != len(pins) or max(pins, default=0) > 48:
        raise SystemExit(f"{board.get('id')}: outputs are at most four, one rgb LED, GPIOs 0-48 each once; got {entries!r}")
    return ",".join(text for text, _ in entries)


PART_CHARGING = {"positive": 1, "negative": -1}
# @req DEV-44: the motion sensors.
MOTION_PARTS = ("bmi270", "lsm6ds", "qmi8658", "icm42670", "kxtj3", "bma530")
# @req PWR-11 @req PWR-12 @req PWR-13 @req PWR-15: the battery and charger chips, whose entry carries no values.
POWER_PARTS = ("bq27220", "bq27427", "max17048", "axp192", "axp202", "axp2101", "sy6970")
# @req HW-285: the boards whose display depends on a power chip rail board_io sets.
PANEL_RAIL_PARTS = ("cores3bl", "ws206pwr")
PARTS_WITHOUT_VALUES = ("rx8130", "pcf85063", "pcf8563", "veml7700", *MOTION_PARTS, *POWER_PARTS, *PANEL_RAIL_PARTS)
# @req DEV-67: the climate sensors, whose values are the GPIO that switches their supply and the level that powers it.
PARTS_WITH_RAIL = ("aht20", "aht30", "sht4x", "shtc3", "sht3x")
# @req HW-237: an e-paper PMIC's VCOM in millivolts below ground (`stored`: the value its maker programmed into the chip, -1), then its
# lines' pins on the board's IO expander.
EPD_POWER_PARTS = ("tps65185", "tps65186")
EPD_POWER_LINES = ("wakeup", "pwrup", "vcom_ctrl")
# @req DEV-44 @req DEV-67 @req HW-237 @req HW-260: no composed setup line carries these yet, because lumilang-tools refuses a part= value
# naming one, whole; board_keys.h alone carries them to the panel.
PARTS_ONLY_IN_FIRMWARE = (*MOTION_PARTS, *PARTS_WITH_RAIL, *POWER_PARTS, *EPD_POWER_PARTS, "iqs323")
# @req DEV-44 @req DEV-67 @req DEV-43 @req PWR-8 @req HW-237 @req HW-260: the build flag that keeps each driver only the boards naming the part need
# (tools/test_boards.py holds the board classes to it); a part a setup line attaches by hand to any board has none.
PART_FLAGS = {"bmi270": "CONFIG_BOARD_IO_MOTION_BMI270", "lsm6ds": "CONFIG_BOARD_IO_MOTION_LSM6DS",
              "qmi8658": "CONFIG_BOARD_IO_MOTION_QMI8658", "icm42670": "CONFIG_BOARD_IO_MOTION_ICM42670",
              "kxtj3": "CONFIG_BOARD_IO_MOTION_KXTJ3", "bma530": "CONFIG_BOARD_IO_MOTION_BMA530", "tps65185": "CONFIG_BOARD_IO_EPD_POWER",
              "tps65186": "CONFIG_BOARD_IO_EPD_POWER", "iqs323": "CONFIG_BOARD_IO_TOUCH_BAR", "aht20": "CONFIG_PANEL_SENSOR_AHT20",
              "aht30": "CONFIG_PANEL_SENSOR_AHT30", "sht4x": "CONFIG_PANEL_SENSOR_SHT4X", "sht3x": "CONFIG_PANEL_SENSOR_SHT3X",
              "shtc3": "CONFIG_PANEL_SENSOR_SHTC3",
              "pcf85063": "CONFIG_PANEL_CLOCK_CHIP", "pcf8563": "CONFIG_PANEL_CLOCK_CHIP", "ina226": "CONFIG_PANEL_POWER_INA226", "bq27220": "CONFIG_PANEL_POWER_TI_GAUGE",
              "bq27427": "CONFIG_PANEL_POWER_TI_GAUGE", "max17048": "CONFIG_PANEL_POWER_MAX17048", "axp192": "CONFIG_PANEL_POWER_PMIC",
              "axp202": "CONFIG_PANEL_POWER_PMIC", "axp2101": "CONFIG_PANEL_POWER_PMIC",
              "cores3bl": "CONFIG_BOARD_IO_PMIC_PANEL", "ws206pwr": "CONFIG_BOARD_IO_PMIC_PANEL", "sy6970": "CONFIG_PANEL_POWER_SY6970"}


def touch_bar_zones(board, entry):
    """An IQS323 touch bar's channel for each of prev, next and act (`zones`, 0-2 each once); it needs its RDY pin as `int`. @req HW-260"""
    zones = entry.get("zones")
    if not isinstance(zones, list) or not all(type(zone) is int for zone in zones) or sorted(zones) != [0, 1, 2] or type(entry.get("int")) is not int:
        raise SystemExit(f"{board.get('id')}: touch bar {entry.get('name')!r} needs zones, its channels 0-2 for prev, next and act, and int, its RDY GPIO")
    return zones


def rail_values(board, entry):
    """A climate sensor's rail GPIO (-1 for none) and the level that powers it. @req DEV-67"""
    rail = entry.get("power") or {}
    if rail and (type(rail.get("gpio")) is not int or rail.get("level") not in LEVELS):
        raise SystemExit(f"{board.get('id')}: sensor {entry.get('name')!r} has power {rail!r}; it is {{gpio, level: high|low}} or absent")
    return [rail.get("gpio", -1), LEVELS.get(rail.get("level"), 1)]


def epd_power_values(board, entry):
    """An e-paper PMIC's VCOM and the expander pins of its lines. @req HW-237"""
    lines = entry.get("expander_pins") if isinstance(entry.get("expander_pins"), dict) else {}
    vcom = -1 if entry.get("vcom_millivolts") == "stored" else entry.get("vcom_millivolts")
    values = [vcom, *(lines.get(line) for line in EPD_POWER_LINES)]
    if not all(isinstance(value, int) and not isinstance(value, bool) for value in values):
        raise SystemExit(f"{board.get('id')}: peripheral {entry.get('name')!r} drives {entry['driver']!r}, which needs vcom_millivolts (or stored) and "
                         f"expander_pins {{{', '.join(EPD_POWER_LINES)}}}")
    return values


def part_values(board, entry):
    """A `driver` part's values after its interrupt: an INA226's shunt in micro-ohms, charging sign and cells in series (the
    sign may be unknown, then 0 and the panel reports no current); a climate sensor's rail GPIO (-1 for none) and the level that
    powers it; an IQS323 touch bar's channel for each key in role order; an e-paper PMIC's VCOM and expander pins; the other chips'
    none. A value missing is an error, never a guess."""
    if entry["driver"] in PARTS_WITHOUT_VALUES:
        return []
    if entry["driver"] in PARTS_WITH_RAIL:
        return rail_values(board, entry)
    if entry["driver"] == "iqs323":
        return touch_bar_zones(board, entry)
    if entry["driver"] in EPD_POWER_PARTS:
        return epd_power_values(board, entry)
    values = [entry.get("shunt_micro_ohms"), PART_CHARGING.get(entry.get("charging"), 0), entry.get("cells")]
    if entry["driver"] != "ina226" or not all(isinstance(value, int) for value in values):
        raise SystemExit(f"{board.get('id')}: peripheral {entry.get('name')!r} drives {entry['driver']!r}; known are ina226 with shunt_micro_ohms "
                         f"and cells, {', '.join(EPD_POWER_PARTS)} with vcom_millivolts and expander_pins, and {', '.join(PARTS_WITHOUT_VALUES)}")
    return values


def part_bus(board, entry):
    """@req HW-172: a peripheral's or sensor's `bus` as `part=` writes it: `touch` for the touch pair (by name or by its pins), `sda.scl` for any
    other bus the file declares; a name the file does not declare is refused."""
    buses, name = i2c_buses(board), entry.get("bus")
    if name not in buses and name != "touch":
        raise SystemExit(f"{board.get('id')}: part {entry.get('name')!r} names bus {name!r}; the file's I2C buses are "
                         f"{sorted(buses) or 'none'}. Fix: name a buses: entry with sda and scl, or `touch`")
    pins = buses.get(name)
    return "touch" if name == "touch" or pins == buses.get("touch") else "%d.%d" % pins


def parts_text(board, in_firmware=False):
    """@req HW-172 @req PWR-8 @req DEV-43 @req DEV-44 @req DEV-67: the `peripherals` and `sensors` a board file gives a `driver` as
    `part=`'s text, "" for none: for a setup line, or `in_firmware` for board_keys.h; the twins and the panel hold the ranges."""
    items = []
    for entry in [entry for key in ("peripherals", "sensors") if isinstance(board.get(key), list) for entry in board[key]]:
        if not isinstance(entry, dict) or not entry.get("driver") or (entry["driver"] in PARTS_ONLY_IN_FIRMWARE and not in_firmware):
            continue
        interrupt = entry.get("int")
        items.append(":".join(str(value) for value in [entry["driver"], part_bus(board, entry), str(entry.get("addr")).strip("\"").lower(),
                                                        "-" if interrupt is None else interrupt, *part_values(board, entry)]))
    return ",".join(items)


def init_spi(pins):
    """An RGB board's 3-wire config bus as a C initialiser body, cs/sck/mosi.

    ST7701 and GC9503 scan only after a register init arrives over this bus,
    so whether it is known is the difference between a candidate the probe can
    test and one it cannot. `expander` is carried distinctly from absent for
    that reason - one board's init is reachable in principle and the other's
    was never looked up. boards/reference/README.md states the field.
    """
    v = (pins or {}).get("init_spi")
    if v == "expander":
        out = [PIN_OFFCHIP] * 3
    elif isinstance(v, dict):
        out = [pin(v.get(k)) if isinstance(v.get(k), int) else PIN_UNKNOWN
               for k in ("cs", "sck", "mosi")]
    else:
        out = [PIN_UNKNOWN] * 3
    return ", ".join(str(x) for x in out)


# @req HW-11
#
# A panel's physics. Millimetres because that is the unit lumilang/TOUCH.md is
# written in, whole millimetres because panel_config_t is the contract with the
# probe and is made of int32s, and rounded here rather than in the board file
# because 88.9 is what 3.5 inches actually is and a board file should say the
# true thing. The rounding moves a density by under a fifth of a percent - far
# inside the transcription error it is protecting against.
def mm(v):
    """A physical dimension: a positive number of millimetres, or absent."""
    if v is None:
        return 0
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise SystemExit(f"a size in mm must be a number, got {v!r}")
    if v <= 0:
        raise SystemExit(f"a size in mm must be positive, got {v!r}")
    return int(round(v))


def active_area(panel):
    """(width, height) in decimal mm: the stated active area, else the pixel pitch times the resolution, else None."""
    pitch = panel.get("pixel_pitch_mm")
    if panel.get("width_mm") is not None and panel.get("height_mm") is not None:
        return float(panel["width_mm"]), float(panel["height_mm"])
    if isinstance(pitch, list) and len(pitch) == 2 and panel.get("width") and panel.get("height"):
        return float(pitch[0]) * int(panel["width"]), float(pitch[1]) * int(panel["height"])
    return None


def whole_millimetres(panel):
    """(width, height) of active_area() in whole mm, as NVS and the setup line carry them; (0, 0) without one."""
    area = active_area(panel)
    return (mm(area[0]), mm(area[1])) if area else (0, 0)


def diagonal_millimetres(board):
    """The pixel grid's corner-to-corner length in decimal mm, as `dmm` carries it: from panel.diagonal_mm, else diagonal_inch
    where no active area is stated (inch stays the stored unit); None without one. A round panel's stated size is its
    diameter, the side of that grid. @req HW-109"""
    panel = board.get("panel") or {}
    inch = board.get("diagonal_inch")
    size = panel.get("diagonal_mm")
    if size is None and isinstance(inch, (int, float)) and not isinstance(inch, bool) and not active_area(panel):
        size = inch * 25.4
    return size * 2 ** 0.5 if panel.get("shape") == "round" and isinstance(size, (int, float)) else size


def pixel_aspect(panel):
    """The setup line's `pxa`: a pixel's width over its height times 1000, from active_area(); None without one."""
    area = active_area(panel)
    if not area or not panel.get("width") or not panel.get("height"):
        return None
    return round(1000 * (area[0] / int(panel["width"])) / (area[1] / int(panel["height"])))


def shape_of(v):
    """rect, round, or nothing said. Refused rather than defaulted: a typo
    that silently becomes `rect` is a round panel laying out in corners it
    does not have, and this generator is the last place it can be caught
    before the value is in a board's NVS."""
    if v is None:
        return ""
    if v not in ("rect", "round"):
        raise SystemExit(f"panel.shape must be rect or round, got {v!r}")
    return v


def rotation_of(panel):
    """@req HW-70. The wiring triple, the mounting degrees (`rotation: 180`, or the triple with `degrees:`) and the degrees
    the picture is shown at (`rotation_shown`, None where unstated: shown as mounted)."""
    stated = panel.get("rotation") or {}
    plain = isinstance(stated, int) and not isinstance(stated, bool)
    wiring, mount = ({}, stated) if plain else (stated, stated.get("degrees", 0))
    shown = panel.get("rotation_shown")   # @req HW-192
    for key, degrees in (("rotation", mount), ("rotation_shown", shown)):
        if degrees is not None and (degrees not in (0, 90, 180, 270) or isinstance(degrees, bool)):
            raise SystemExit(f"panel.{key} must be 0, 90, 180 or 270 degrees, got {degrees!r}")
    return wiring, mount, shown


def emit_pins(names, src):
    return ", ".join(str(pin(src.get(n))) for n in names)


def data_bus(src):
    """Parallel data lines, D0 first. Absent or unknown -> all unknown."""
    d = src.get("data")
    if not isinstance(d, list):
        return [PIN_UNKNOWN] * 16, 0
    pins = [pin(x) for x in d]
    width = len(pins)
    return pins + [PIN_UNKNOWN] * (16 - width), width


def as_list(v):
    return v if isinstance(v, list) else [v]


# An inert board file is commented out and read by nothing: an all-comment YAML document loads as
# None, not {}, so a reader that skips this check fails on its first attribute access.
def is_inert(doc):
    return not doc or not doc.get("id")


def hold_header(docs):
    """panel/main/board_hold.h: GPIOs a board file says to hold at a level from boot (`hold:`), and a refusal of a
    malformed `power_enable`, its successor that the setup line carries, and of the other setup-line parts a board
    file states: expander holds and pull-up releases, a coprocessor's pins. @req HW-23 @req HW-83 @req HW-88"""
    for board in docs:
        power_enable_text(board)
        outputs_text(board)
        wake_text(board)
        parts_text(board, in_firmware=True)
        hold_lists(board)
        expander_pull_up(board.get("io_expander") or {})
        sdio_pins(board)
    holds = [(b["id"], k, v) for b in docs for k, v in (b.get("hold") or {}).items()]
    lines = ["/* Generated by tools/boardgen.py from the board files' `hold:` - do not edit. @req HW-23 */",
             "#pragma once", "", '#include "board_io_power.h"', "",
             "typedef struct { const char *board; int gpio; int level; const char *why; } board_hold_t;", "",
             "static const board_hold_t BOARD_HOLDS[] = {"]
    for bid, name, v in holds:
        lines.append("    {%s, %d, %d, %s}," % (c_str(bid), pin(v["gpio"]), 1 if v["level"] == "high" else 0, c_str(name)))
    lines += ["    {0, -1, 0, 0},", "};", "",
              "/* @req HW-186. The expander pins `chg=` may hold on each board: its `expander_hold:` entries marked `charge: true`. */",
              "static const board_io_charge_pin_t BOARD_CHARGE_PINS[] = {"]
    for board in docs:
        lines += ["    {%s, 0x%02x, %d}," % (c_str(board["id"]), address, charge_pin) for address, charge_pin, _ in hold_lists(board)[1]]
    lines += ["    {0, 0, 0},", "};", ""]
    return "\n".join(lines)


# SOC_HP_I2C_NUM (else SOC_I2C_NUM) per chip, ESP-IDF soc_caps.h: the buses board_io's layer (board_io_i2c.c) can open at once. @req HW-48
I2C_PORTS = {"ESP32": 2, "ESP32-S2": 2, "ESP32-S3": 2, "ESP32-C3": 1, "ESP32-C6": 1, "ESP32-P4": 2}


def i2c_buses(b):
    """name -> (sda, scl): each `buses:` entry that gives both, and the touch controller's pins as `touch`. @req HW-48"""
    out = {k: (v["sda"], v["scl"]) for k, v in (b.get("buses") or {}).items()
           if isinstance(v, dict) and isinstance(v.get("sda"), int) and isinstance(v.get("scl"), int)}
    tp = (b.get("touch") or {}).get("pins") or {}
    if isinstance(tp.get("sda"), int) and isinstance(tp.get("scl"), int):
        out["touch"] = (tp["sda"], tp["scl"])
    return out


def i2c_parts(b):
    """(label, bus name, addr) of every part that sits on an I2C bus: touch, sensors, peripherals, a revision's expander."""
    t, parts = b.get("touch") or {}, []
    if "touch" in i2c_buses(b) and t.get("addr"):
        parts.append((f"touch {t.get('controller')}", "touch", t["addr"]))
    parts += [(f"sensor {s.get('chip')}", s.get("bus"), s.get("addr")) for s in b.get("sensors") or []]
    parts += [(f"peripheral {p.get('name')} ({p.get('part')})", p.get("bus"), p.get("addr"))
              for p in b.get("peripherals") or [] if p.get("bus") or p.get("addr")]
    parts += [(f"io_expander of revision {r.get('id')}", e.get("bus"), e.get("addr"))
              for r in b.get("revisions") or [] for e in [r.get("io_expander")] if e]
    e = b.get("io_expander")   # @req HW-67: the expander the panel drives
    return parts + ([(f"io_expander {e.get('chip')}", e.get("bus"), e.get("addr"))] if e else [])


# @req HW-67 @req HW-89. What a board routes through its io_expander, in panel_config_t's expander_pins order.
EXPANDER_ROLES = ("backlight", "lcd_reset", "lcd_power", "touch_reset", "lcd_init_cs", "lcd_init_sck", "lcd_init_sda")


def expander_of(b):
    """(chip, addr, sda, scl, pins, low mask) of the board's io_expander, or None. @req HW-67"""
    e = b.get("io_expander")
    if not e:
        return None
    sda, scl = check_i2c(b)[e["bus"]]
    pins = [e[r] if isinstance(e.get(r), int) else -1 for r in EXPANDER_ROLES]
    return str(e.get("chip", "")), int(str(e["addr"]), 0), sda, scl, pins, expander_low(e)


# @req HW-67. Every expander-driven panel and touch reset in the vendors' board support is active low.
EXPANDER_LOW_BY_DEFAULT = ("lcd_reset", "touch_reset")


def expander_low(e):
    """The active-low mask of an io_expander block: both resets low unless `active_high` lists them, backlight
    and power high unless `active_low` does. A role in both lists, or a name that is no role, is refused, so a
    panel is never held in reset by a polarity nobody stated. @req HW-67"""
    low, high = set(e.get("active_low") or []), set(e.get("active_high") or [])
    unknown = (low | high) - set(EXPANDER_ROLES)
    if unknown or low & high:
        raise SystemExit(f"io_expander: {sorted(unknown)} name no role ({', '.join(EXPANDER_ROLES)})" if unknown
                         else f"io_expander: {sorted(low & high)} listed both active_low and active_high")
    return sum(1 << i for i, r in enumerate(EXPANDER_ROLES)
               if r in low or (r in EXPANDER_LOW_BY_DEFAULT and r not in high))


def expander_pull_up(expander):
    """The pull_up_release mask: roles released to the chip's pull-up rather than driven high, which only a
    PI4IOE5V6408 can do here; another chip, or a name that is no role, is refused. @req HW-67"""
    roles = set(expander.get("pull_up_release") or [])
    if roles - set(EXPANDER_ROLES):
        raise SystemExit(f"io_expander: pull_up_release {sorted(roles - set(EXPANDER_ROLES))} name no role")
    if roles and "6408" not in str(expander.get("chip", "")):
        raise SystemExit(f"io_expander: pull_up_release needs a chip with pull-up control here (PI4IOE5V6408), "
                         f"not {expander.get('chip')!r}")
    return sum(1 << index for index, role in enumerate(EXPANDER_ROLES) if role in roles)


def hold_entry(entry):
    """(address, pin, level) of one expander_hold entry, None for one that is not a 7-bit "0x.." address, a pin 0-15,
    high or low, and a `charge` that is true or false when stated. @req HW-186"""
    if not isinstance(entry, dict) or not str(entry.get("addr", "")).lower().startswith("0x"):
        return None
    try:
        address = int(str(entry["addr"]), 16)
    except ValueError:
        return None
    pin, level = entry.get("pin"), LEVELS.get(entry.get("level"))
    usable = 0x08 <= address <= 0x77 and type(pin) is int and 0 <= pin <= 15 and level is not None
    return (address, pin, level) if usable and type(entry.get("charge", False)) is bool else None


def hold_lists(board):
    """@req HW-186: `expander_hold: [{addr, pin, level[, charge]}]` as ([exhold holds], [chg holds]) of (address, pin, level),
    the entries marked `charge: true` second. Refused unless 1-4 of each, each address and pin once in all, on a board
    with an io_expander (its chip and bus)."""
    entries = board.get("expander_hold") or []
    holds = [hold_entry(entry) for entry in entries]
    charge = [hold for hold, entry in zip(holds, entries) if hold and entry.get("charge")] if None not in holds else []
    plain = [hold for hold in holds if hold not in charge]
    if entries and (not board.get("io_expander") or None in holds or max(len(plain), len(charge)) > 4
                    or len({hold[:2] for hold in holds}) != len(holds)):
        raise SystemExit(f"{board.get('id')}: expander_hold has a bad entry, a repeated pin or no io_expander. "
                         f"Fix: state an address, pin and level in each entry, four at most per kind")
    return plain, charge


def hold_text(holds):
    return ",".join(f"0x{address:02x}:{pin}:{level}" for address, pin, level in holds)


def expander_hold_text(board):
    """@req HW-186: the entries of `expander_hold:` not marked `charge` as `exhold=`'s text, "" for none."""
    return hold_text(hold_lists(board)[0])


def charge_hold_text(board):
    """@req HW-186: the entries of `expander_hold:` marked `charge: true` as `chg=`'s text, "" for none."""
    return hold_text(hold_lists(board)[1])


# @req HW-88. The coprocessor link's pins in the order `sdio=` carries them.
SDIO_LINES = ("clk", "cmd", "d0", "d1", "d2", "d3", "reset")


def sdio_pins(board):
    """A coprocessor's SDIO pins in SDIO_LINES order, [] for a board without one; a partial set is refused."""
    pins = (board.get("coprocessor") or {}).get("pins") or {}
    if not pins:
        return []
    if any(type(pins.get(line)) is not int for line in SDIO_LINES):
        raise SystemExit(f"{board.get('id')}: coprocessor.pins names {', '.join(SDIO_LINES)}, each a GPIO; got {pins!r}")
    return [pins[line] for line in SDIO_LINES]


# @req DEV-70. The one UART co-processor protocol the panel speaks: Seeed's packets, COBS-framed, at this rate (HW-215).
LINK_FRAMING, LINK_BAUD = "cobs", 115200


def coprocessor_link_of(link):
    """[tx, rx] of a `coprocessor` entry on the panel's COBS UART protocol, else None."""
    link = link or {}
    if link.get("transport") != "uart" or (link.get("framing"), link.get("baud")) != (LINK_FRAMING, LINK_BAUD):
        return None
    return [link["tx"], link["rx"]] if all(type(link.get(line)) is int for line in ("tx", "rx")) else None


def coprocessor_link_pins(board):
    """A board file's co-processor on a COBS UART as `colink=`'s tx and rx, [] for a board without one; another framing, rate
    or pin is refused."""
    link = board.get("coprocessor") or {}
    if link.get("transport") != "uart":
        return []
    pins = coprocessor_link_of(link)
    if not pins:
        raise SystemExit(f"{board.get('id')}: a uart coprocessor is {{framing: {LINK_FRAMING}, baud: {LINK_BAUD}, tx, rx}}, each pin a GPIO; got {link!r}")
    return pins


def check_i2c(b):
    """Refuse a board whose buses or parts cannot work: an unknown bus, a clash, a shared pin, too few ports. @req HW-48"""
    who, buses, seen = b["id"], i2c_buses(b), {}
    for label, bus, addr in i2c_parts(b):
        if bus not in buses:
            raise SystemExit(f"{who}: {label} names bus {bus!r}; the board's I2C buses are {sorted(buses) or 'none'} "
                             f"(a buses: entry with sda and scl, or `touch`)")
        try:
            a = int(str(addr), 0)
        except ValueError:
            a = -1
        if not 0x08 <= a <= 0x77:
            raise SystemExit(f"{who}: {label} needs a 7-bit I2C addr (0x08..0x77), got {addr!r}")
        if (bus, a) in seen:
            raise SystemExit(f"{who}: {seen[bus, a]} and {label} are both at I2C address 0x{a:02x} on bus {bus!r} "
                             f"(SDA {buses[bus][0]}, SCL {buses[bus][1]}). Fix: move one to a second bus "
                             f"or another address.")
        seen[bus, a] = label
    pairs = sorted(set(buses.values()))
    for i, p in enumerate(pairs):
        for q in pairs[i + 1:]:
            if set(p) & set(q):
                raise SystemExit(f"{who}: I2C buses {p} and {q} share a pin; a pin belongs to one bus")
    chip = (b.get("mcu") or {}).get("chip")
    if pairs and len(pairs) > I2C_PORTS.get(chip, 0):
        raise SystemExit(f"{who}: declares {len(pairs)} I2C bus(es) but {chip} has {I2C_PORTS.get(chip, 'no known number of')} "
                         f"port(s); share a bus or drop one")
    return buses


# The console UART0's TX/RX and the USB-Serial-JTAG D-/D+ per chip (ESP-IDF soc/<chip>/include/soc/*_pins.h). @req HW-58
CONSOLE_PINS = {"ESP32": {1, 3}, "ESP32-S2": {43, 44}, "ESP32-S3": {43, 44, 19, 20}, "ESP32-C3": {21, 20, 18, 19},
                "ESP32-C6": {16, 17, 12, 13}, "ESP32-P4": {37, 38, 24, 25}}
# The UARTs a chip has besides UART0, the console: plugin port n is UART_NUM_1 + n (SOC_UART_HP_NUM - 1). @req HW-58
PLUGIN_UARTS = {"ESP32": 2, "ESP32-S2": 1, "ESP32-S3": 2, "ESP32-C3": 1, "ESP32-C6": 1, "ESP32-P4": 4}
PORT_RESERVED_MAX = 8   # board_port_t.reserved


def i2c_port(board, name, entry, pins, parts):
    """The addresses on one exposed I2C bus, refusing the panel's own bus unless it says `shareable`. @req HW-58"""
    on_bus = [(label, int(str(address), 0)) for label, bus, address in parts
              if bus == name or (bus == "touch" and i2c_buses(board).get("touch") == pins)]
    own = [label for label, _ in on_bus if label.startswith(("touch", "io_expander"))]
    if own and not entry.get("shareable"):
        raise SystemExit(f"{board['id']}: I2C bus {name!r} carries {', '.join(own)}, so plugins may not have it. "
                         f"Fix: expose another bus, or say `shareable: true`")
    if len(on_bus) > PORT_RESERVED_MAX:
        raise SystemExit(f"{board['id']}: bus {name!r} has {len(on_bus)} parts, over {PORT_RESERVED_MAX}. Fix: move one")
    return sorted(address for _, address in on_bus)


def uart_port(board, name, entry):
    """An exposed UART's (tx, rx), refusing console or USB-Serial-JTAG pins unless `console: allow`. @req HW-58"""
    chip = (board.get("mcu") or {}).get("chip")
    clash = {entry["tx"], entry["rx"]} & CONSOLE_PINS.get(chip, set())
    if clash and entry.get("console") != "allow":
        raise SystemExit(f"{board['id']}: UART {name!r} sits on {chip} console pins {sorted(clash)}. "
                         f"Fix: say `console: allow` if the panel never uses them")
    return entry["tx"], entry["rx"]


def plugin_ports(board):
    """HW-58: (kind, index, pin a, pin b, reserved addrs) per `buses:` entry with `plugins: true`; I2C is (sda, scl),
    UART (tx, rx), at most as many UARTs as the chip has besides UART0."""
    i2c, parts, out = check_i2c(board), i2c_parts(board), []
    for name, entry in (board.get("buses") or {}).items():
        if not isinstance(entry, dict) or not entry.get("plugins"):
            continue
        index = sum(1 for kind, *_ in out if kind == ("i2c" if name in i2c else "uart"))
        if name in i2c:
            out.append(("i2c", index, *i2c[name], i2c_port(board, name, entry, i2c[name], parts)))
        elif isinstance(entry.get("tx"), int) and isinstance(entry.get("rx"), int):
            chip = (board.get("mcu") or {}).get("chip")
            if index >= PLUGIN_UARTS.get(chip, 1):
                raise SystemExit(f"{board['id']}: UART {name!r} is plugin UART {index + 1}; {chip} has "
                                 f"{PLUGIN_UARTS.get(chip, 1)} besides the console. Fix: drop one")
            out.append(("uart", index, *uart_port(board, name, entry), []))
        else:
            raise SystemExit(f"{board['id']}: bus {name!r} says `plugins: true` and is neither I2C nor UART. "
                             f"Fix: give it sda and scl, or tx and rx")
    return out


def ports_header(docs):
    """panel/main/board_ports.h: the buses and ports a board file exposes to plugins (`plugins: true`). @req HW-58"""
    lines = ["/* Generated by tools/boardgen.py from the board files' `plugins: true` buses - do not edit. @req HW-58 */",
             "#pragma once", "", "#include <stdint.h>", "",
             "/* kind 'i': I2C, reserved = the addresses the board's own parts hold on it; 'u': UART. */",
             "typedef struct { const char *board; char kind; uint8_t index; int sda_or_tx, scl_or_rx; "
             "uint8_t reserved_count; uint8_t reserved[%d]; } board_port_t;" % PORT_RESERVED_MAX, "",
             "static const board_port_t BOARD_PORTS[] = {"]
    for board in docs:
        for kind, index, first_pin, second_pin, reserved in plugin_ports(board):
            held = ", ".join("0x%02x" % address for address in reserved) or "0"
            lines.append("    {%s, '%s', %d, %d, %d, %d, {%s}}," % (c_str(board["id"]), kind[0], index, first_pin, second_pin,
                                                                 len(reserved), held))
    lines += ["    {0, 0, 0, -1, -1, 0, {0}},", "};", ""]
    return "\n".join(lines)


KEY_SLOTS = 6   # panel_config_t.keys, NVS k0..k5
CHEMISTRIES = ["lipo"]   # panel/main/power_battery.h's power_chemistry_t, in its order


def battery_fields(board):
    """@req HW-132. [adc, divider in hundredths, enable, chemistry code] from `battery:`, as the setup line's batt= and NVS
    bat0..bat3 carry them; None for a board with no sense line (`adc: none`, or no battery). A sense line without its
    divider, a pin off the chip or a chemistry this build has no curve for is refused."""
    cell = board.get("battery") or {}
    adc = cell.get("adc")
    if type(adc) is not int:
        return None
    divider, enable, chemistry = cell.get("divider"), cell.get("enable"), cell.get("chemistry", "lipo")
    if type(divider) not in (int, float) or divider <= 0 or divider > 100:
        raise SystemExit(f"{board['id']}: battery.adc without a battery.divider above 0 and at most 100. Fix: state the divider")
    for pin_name, value in (("adc", adc), ("enable", enable)):
        if value is not None and not (type(value) is int and 0 <= value <= 48):
            raise SystemExit(f"{board['id']}: battery.{pin_name} {value!r} is not a GPIO 0-48. Fix: use the pin number")
    if chemistry not in CHEMISTRIES:
        raise SystemExit(f"{board['id']}: battery.chemistry {chemistry!r} has no curve; known: {', '.join(CHEMISTRIES)}. Fix: use one of them")
    return [adc, round(divider * 100), -1 if enable is None else enable, CHEMISTRIES.index(chemistry)]


LIGHT_KINDS = {"phototransistor": 1, "photoresistor": 2}   # @req DEV-69: panel/main/adc_light.h's adc_light_kind_t


def light_fields(board):
    """@req DEV-69. [ADC pin, kind code, load ohms, pull-up ohms, power GPIO, power level] from the `sensors:` entry with an `adc`
    pin, as the setup line's light= and NVS lt0..lt5 carry them, -1 for what the board lacks; None for a board with none. A
    phototransistor needs its load, a photoresistor its pull-up; anything else malformed is refused."""
    found = [entry for entry in board.get("sensors") or [] if isinstance(entry, dict) and "adc" in entry]
    if not found:
        return None
    if len(found) > 1:
        raise SystemExit(f"{board.get('id')}: {len(found)} sensors name an adc pin; the panel reads one. Fix: keep one")
    entry, rail = found[0], found[0].get("power") or {}
    problem = light_problem(entry, rail)
    if problem:
        raise SystemExit(f"{board.get('id')}: sensor {entry.get('name')!r} {problem}")
    ohms = [entry.get(key, -1) for key in ("load_ohms", "pull_up_ohms")]
    return [entry["adc"], LIGHT_KINDS[entry["kind"]], *ohms, rail.get("gpio", -1), LEVELS.get(rail.get("level"), -1)]


def is_gpio(value):
    return type(value) is int and 0 <= value <= 48


def light_problem(entry, rail):
    """What makes a light sensor entry unreadable, or None. @req DEV-69"""
    needed = {"phototransistor": "load_ohms", "photoresistor": "pull_up_ohms"}.get(entry.get("kind"))
    if not needed:
        return f"has kind {entry.get('kind')!r}; known are {', '.join(LIGHT_KINDS)}. Fix: name the circuit's kind"
    ohms = [entry.get(key, -1) for key in ("load_ohms", "pull_up_ohms")]
    if not is_gpio(entry["adc"]) or type(entry.get(needed)) is not int or entry[needed] <= 0 \
            or not all(type(value) is int and (value > 0 or value == -1) for value in ohms):
        return f"needs adc a GPIO 0-48, {needed} whole ohms above 0 and any other resistor likewise. Fix: state them"
    if rail and (not is_gpio(rail.get("gpio")) or rail["gpio"] == entry["adc"] or rail.get("level") not in LEVELS):
        return f"has power {rail!r}; it is {{gpio: 0-48 not the adc pin, level: high|low}} or absent"
    return None


BATTERY_FACTS = ("charging", "external", "present")   # @req HW-183: bsense='s order
SENSE_RULES = {"current_sign": "ina226"}   # a rule and the driver whose reading it takes


def battery_sense_text(board):
    """@req HW-183. `bsense=`'s text for the facts `battery:` states, in BATTERY_FACTS' order: `G:L` for {pin, level}, the
    rule for {part, rule}, `-` for a fact not stated and trailing ones left out; "" for none. Anything malformed is refused."""
    cell = board.get("battery") or {}
    parts = {entry.get("name"): entry for entry in board.get("peripherals") or [] if isinstance(entry, dict)}
    items = [sense_text(f"{board['id']}: battery.{fact}", cell[fact], parts) if fact in cell else "-" for fact in BATTERY_FACTS]
    while items and items[-1] == "-":
        items.pop()
    return ",".join(items)


def sense_text(who, source, parts):
    """One fact's reading as the line's text, or a refusal naming the fact and the fix."""
    if not isinstance(source, dict) or set(source) not in ({"pin", "level"}, {"part", "rule"}):
        raise SystemExit(f"{who} is {{pin, level}} or {{part, rule}}, got {source!r}. Fix: state one of the two forms")
    if "pin" in source:
        if not (type(source["pin"]) is int and 0 <= source["pin"] <= 48) or source["level"] not in ("high", "low"):
            raise SystemExit(f"{who}: pin {source['pin']!r} at level {source['level']!r}. Fix: a GPIO 0-48 read high or low")
        return f"{source['pin']}:{int(source['level'] == 'high')}"
    rule, part = source["rule"], parts.get(source["part"])
    if rule not in SENSE_RULES:
        raise SystemExit(f"{who}: rule {rule!r} is unknown; known: {', '.join(SENSE_RULES)}. Fix: use one of them")
    if part is None:
        raise SystemExit(f"{who}: no peripherals entry is named {source['part']!r}. Fix: name one the file states")
    if part.get("driver") != SENSE_RULES[rule] or part.get("charging") not in ("positive", "negative"):
        raise SystemExit(f"{who}: {rule} reads an {SENSE_RULES[rule]} whose charging orientation is stated; {source['part']} is not one. "
                         "Fix: state its driver and charging")
    return rule


def rgb_clock(board):
    """@req UI-119: an rgb board file's `panel.timing.pclk_hz`, the clock the Display screen's picks climb to; 0 for another bus or none stated."""
    panel = board.get("panel") or {}
    clock = (panel.get("timing") or {}).get("pclk_hz")
    return clock if panel.get("interface") == "rgb" and type(clock) is int and clock > 0 else 0


def rgb_clock_min(board):
    """@req HW-197: an rgb board file's `panel.timing.pclk_min_hz`, the lowest clock the Display screen offers; 0 when none is stated.
    A stated minimum names its source (`pclk_min_source`: a datasheet page or a dated measurement) and does not exceed the board's clock."""
    timing = (board.get("panel") or {}).get("timing") or {}
    minimum = timing.get("pclk_min_hz")
    if minimum is None or (board.get("panel") or {}).get("interface") != "rgb":
        return 0
    if type(minimum) is not int or not 0 < minimum <= (rgb_clock(board) or 0):
        raise SystemExit(f"{board.get('id')}: panel.timing.pclk_min_hz {minimum!r} is not a positive whole number up to pclk_hz. Fix: state the datasheet's minimum in hertz")
    if not str(timing.get("pclk_min_source") or "").strip():
        raise SystemExit(f"{board.get('id')}: panel.timing.pclk_min_hz has no pclk_min_source. Fix: name the datasheet page or the dated measurement it comes from")
    return minimum


def keys_header(docs):
    """panel/main/board_keys.h: each keyed board's key GPIOs by id, for a configuration stored without `k0`, each board's
    `part=` text, for one stored without `part`, and each rgb board's own pixel clock, the Display screen's ceiling, and the minimum its file states. @req HW-42 @req HW-172 @req UI-119 @req HW-197"""
    lines = ["/* Generated by tools/boardgen.py from the board files' `keys:`, `peripherals:` and rgb `timing:` - do not edit. @req HW-42 @req HW-172 @req UI-119 */",
             "#pragma once", "",
             "/* key_gpios()'s rule, as the setup line's keys= and NVS k0..k5 carry it; -1 = none. */",
             "typedef struct { const char *board; int keys[%d]; } board_keys_t;" % KEY_SLOTS, "",
             "static const board_keys_t BOARD_KEYS[] = {"]
    for board in docs:
        gpios = key_gpios(board)
        if not gpios:
            continue
        if len(gpios) > KEY_SLOTS:
            raise SystemExit(f"{board['id']}: {len(gpios)} keys, over the panel's {KEY_SLOTS}. Fix: declare fewer")
        padded = gpios + [PIN_UNKNOWN] * (KEY_SLOTS - len(gpios))
        lines.append("    {%s, {%s}}," % (c_str(board["id"]), ", ".join(map(str, padded))))
    lines += ["    {0, {%s}}," % ", ".join(["-1"] * KEY_SLOTS), "};", ""]
    lines += ["/* knob_fields()'s: a board's rotary encoder, which an image without the knob does not link. */",
              "typedef struct { const char *board; int knob[3]; } board_knob_t;", "",
              "static const __attribute__((unused)) board_knob_t BOARD_KNOBS[] = {"]
    lines += ["    {%s, {%s}}," % (c_str(board["id"]), ", ".join(map(str, knob))) for board in docs if (knob := knob_fields(board))]
    lines += ["    {0, {-1, -1, -1}},", "};", ""]
    lines += ["typedef struct { const char *board; const char *parts; } board_parts_t;", "",
              "static const board_parts_t BOARD_PARTS[] = {"]
    lines += ["    {%s, %s}," % (c_str(board["id"]), c_str(text)) for board in docs if (text := parts_text(board, in_firmware=True))]
    lines += ["    {0, 0},", "};", ""]
    lines += ["typedef struct { const char *board; int pclk_hz, pclk_min_hz; } board_clock_t;", "",
              "static const board_clock_t BOARD_CLOCKS[] = {"]
    lines += ["    {%s, %d, %d}," % (c_str(board["id"]), clock, rgb_clock_min(board)) for board in docs if (clock := rgb_clock(board))]
    lines += ["    {0, 0, 0},", "};", ""]
    return "\n".join(lines)


# ---------------------------------------------------------------------------------------------- wake sources (PWR-9, HW-173)
# The rules of panel/main/wake_source.c's wake_registry_add, restated; panel/test/wake_vectors.json holds the cases both run,
# and test_boards.py reads the C enums and action table so the two cannot drift.

WAKE_MODES = ("active", "display_off", "light", "deep", "hibernate", "power_off_alarm")
WAKE_CLASSES = ("timer", "gpio", "touch", "control", "serial", "network", "expander", "pmic", "rtc_alarm", "motion",
                "presence", "voice", "ulp", "touch_pad")
WAKE_ACTIONS = ("check_in", "consume_press", "display_on", "service_link", "hold_awake", "power_off", "ignore")
WAKE_LEVELS = ("low", "high", "edge")
WAKE_PULLS = ("none", "up", "down", "external")
WAKE_STATUSES = ("ok", "registry_full", "name", "implicit_class", "field", "action_not_allowed", "pin", "voice_mode",
                 "mode_not_wakeable", "pad_not_deep", "pad_not_light", "level_conflict", "pin_claimed")
WAKE_SOURCE_MAX = 8
WAKE_PIN_MAX = 63
WAKE_AWAKE_MODES = {"active", "display_off"}
WAKE_DEEP_MODES = {"deep", "hibernate", "power_off_alarm"}
WAKE_SLEEP_MODES = WAKE_DEEP_MODES | {"light"}
WAKE_PIN_CLASSES = {"gpio", "touch", "expander", "pmic", "rtc_alarm", "motion", "presence", "touch_pad"}
WAKE_ALLOWED_ACTIONS = {
    "timer": {"check_in", "ignore"},
    "gpio": {"consume_press", "display_on", "hold_awake", "ignore"},
    "touch": {"consume_press", "display_on", "ignore"},
    "control": {"display_on", "ignore"},
    "serial": {"hold_awake", "service_link", "ignore"},
    "network": {"service_link", "check_in", "ignore"},
    "expander": {"consume_press", "display_on", "check_in", "ignore"},
    "pmic": {"consume_press", "display_on", "power_off", "check_in", "ignore"},
    "rtc_alarm": {"check_in", "display_on", "ignore"},
    "motion": {"display_on", "ignore"},
    "presence": {"display_on", "ignore"},
    "voice": {"display_on", "ignore"},
    "ulp": {"check_in", "display_on", "ignore"},
    "touch_pad": {"consume_press", "display_on", "ignore"},
}


def wake_pads(ranges):
    """The pins of a target's `[[first, last], ...]` as a set."""
    return {pad for first, last in ranges for pad in range(first, last + 1)}


def wake_ranges(pads):
    """A set of pins as `[[first, last], ...]`, the form the target tables and vectors use."""
    found = []
    for pad in sorted(pads):
        if found and found[-1][1] == pad - 1:
            found[-1][1] = pad
        else:
            found.append([pad, pad])
    return found


def wake_range_text(ranges):
    return ", ".join(str(first) if first == last else f"{first}-{last}" for first, last in ranges) or "none"


def _wake_number(names, value):
    """A name's index, a number as it is (a vector may plant an out-of-range one), else -1."""
    if isinstance(value, int) and not isinstance(value, bool):
        return value
    return names.index(value) if value in names else -1


def _wake_fields(source):
    """check_fields: the status of a source's own fields, or None."""
    if not source.get("id"):
        return "name"
    wake_class = _wake_number(WAKE_CLASSES, source.get("class"))
    if not 0 <= wake_class < len(WAKE_CLASSES):
        return "field"
    name = WAKE_CLASSES[wake_class]
    if name in ("timer", "control"):
        return "implicit_class"
    modes = source.get("modes") or []
    action = _wake_number(WAKE_ACTIONS, source.get("action"))
    if (not modes or any(mode not in WAKE_MODES for mode in modes) or not 0 <= _wake_number(WAKE_LEVELS, source.get("level", "edge")) < 3
            or not 0 <= _wake_number(WAKE_PULLS, source.get("pull", "none")) < 4 or not 0 <= action < len(WAKE_ACTIONS)):
        return "field"
    return None if WAKE_ACTIONS[action] in WAKE_ALLOWED_ACTIONS[name] else "action_not_allowed"


def _wake_pin(source):
    pin, modes = source.get("pin", -1), set(source["modes"])
    if not isinstance(pin, int) or pin < -1 or pin > WAKE_PIN_MAX:
        return "pin"
    name = WAKE_CLASSES[_wake_number(WAKE_CLASSES, source["class"])]
    if name in WAKE_PIN_CLASSES:
        polled = name not in ("gpio", "touch_pad") and modes <= WAKE_AWAKE_MODES
        return "pin" if pin < 0 and not polled else None
    return "pin" if pin >= 0 else None


def _wake_chip(target, source):
    name, modes, pin = WAKE_CLASSES[_wake_number(WAKE_CLASSES, source["class"])], set(source["modes"]), source.get("pin", -1)
    if name == "voice" and modes - WAKE_AWAKE_MODES:
        return "voice_mode"
    if modes - set(target["class_modes"].get(name, [])):
        return "mode_not_wakeable"
    if pin < 0:
        return None
    if modes & WAKE_DEEP_MODES and pin not in wake_pads(target["deep_pads"]):
        return "pad_not_deep"
    if "light" in modes and pin not in wake_pads(target["light_pads"]):
        return "pad_not_light"
    return None


def _wake_others(registry, target, source):
    modes, pin = set(source["modes"]), source.get("pin", -1)
    for other in registry:
        if other["id"] == source["id"]:
            return "name"
        if pin >= 0 and other.get("pin", -1) == pin:
            return "pin_claimed"
        if (modes & WAKE_DEEP_MODES and pin >= 0 and other.get("pin", -1) >= 0 and set(other["modes"]) & WAKE_DEEP_MODES
                and _wake_number(WAKE_LEVELS, other.get("level", "edge")) != _wake_number(WAKE_LEVELS, source.get("level", "edge"))
                and not target["level_per_pin"]):
            return "level_conflict"
    return None


def wake_add(registry, target, source):
    """wake_registry_add over a list of accepted sources: the status name, and the source joins the list on "ok"."""
    if len(registry) >= WAKE_SOURCE_MAX:
        return "registry_full"
    status = _wake_fields(source) or _wake_pin(source) or _wake_chip(target, source) or _wake_others(registry, target, source) or "ok"
    if status == "ok":
        registry.append(source)
    return status


def wake_parts(board):
    """{part name: its interrupt pin as the file states it (a buses name or a GPIO), or None}: the touch controller, the
    io_expander block and each peripheral by its name. A part's own `int` is where its wake source gets its pin (HW-173)."""
    found = {}
    if board.get("touch"):
        found["touch"] = (board["touch"].get("pins") or {}).get("int")
    if board.get("io_expander"):
        found["io_expander"] = board["io_expander"].get("int")
    for entry in board.get("peripherals") or []:
        if isinstance(entry, dict) and entry.get("name"):
            found[entry["name"]] = entry.get("int")
    return found


def _named_gpios(prefix, mapping, skip=()):
    return {f"{prefix}.{role}": value for role, value in (mapping or {}).items() if role not in skip}


def _wake_claims(board):
    """{GPIO: what holds it} for the pins a wake source must not share: the display, the touch bus, the buses, the holds and power enables."""
    named = _named_gpios("panel.pins", (board.get("panel") or {}).get("pins"))
    named.update(_named_gpios("touch.pins", (board.get("touch") or {}).get("pins"), skip=("int",)))
    named.update({f"hold.{name}": (entry or {}).get("gpio") for name, entry in (board.get("hold") or {}).items()})
    named.update({f"power_enable[{index}]": entry.get("gpio") for index, entry in enumerate(board.get("power_enable") or [])})
    for bus, value in (board.get("buses") or {}).items():
        named.update(_named_gpios(f"buses.{bus}", value if isinstance(value, dict) else {}))
    return {gpio: why for why, gpio in named.items() if type(gpio) is int and gpio >= 0}


def _wake_source_pin(board, source, parts):
    """(pin, problem): the GPIO a source's `pin` buses name, or its part's interrupt, as a number; -1 when it has none."""
    buses = board.get("buses") or {}
    if "pin" in source:
        value = buses.get(source["pin"])
        if type(value) is not int:
            return -1, f"{source['id']}: pin {source['pin']!r} is not a native GPIO in buses"
        return value, None
    if "part" in source:
        value = parts[source["part"]]
        value = buses.get(value, value) if isinstance(value, str) else value
        return (value if type(value) is int else -1), None
    return -1, None


def _wake_mode_problems(board, target, parts):
    """Rules 1 and 6 for the block's `sleep_modes`."""
    who, modes = board.get("id"), set((board["wake"].get("sleep_modes") or {"display_off": {}}))
    problems = []
    unknown = sorted(modes - set(WAKE_MODES))
    if unknown:
        problems.append(f"{who}: wake.sleep_modes names {unknown}; the modes are {', '.join(WAKE_MODES)}")
    beyond = sorted(modes - set(target["sleep_modes"]) - set(unknown))
    if beyond:
        problems.append(f"{who}: rule 1: the chip cannot enter {beyond}; it can enter {target['sleep_modes']}")
    if modes & {"hibernate", "power_off_alarm"} and not board.get("battery"):
        problems.append(f"{who}: rule 6: hibernate and power_off_alarm need a battery: block")
    if "power_off_alarm" in modes and not parts.keys() & {"rtc", "pmic"}:
        problems.append(f"{who}: rule 6: power_off_alarm needs an rtc or pmic part in the file")
    return problems


def _wake_voice_problems(label, entry, parts):
    """Rule 7 beyond the modes: a microphone part and an explicit off."""
    found = [] if "microphone" in parts else [f"{label}: rule 7: voice needs a microphone part in the file"]
    return found + ([] if entry.get("default") == "off" else [f"{label}: rule 7: voice states default: off"])


def _wake_entry(board, entry, parts, claims):
    """(source or None, problems) of one `sources:` row: its pin resolved, the rules that need the file (1, 5, 7, 8) applied; None when it cannot be judged further."""
    who, modes = board.get("id"), set((board["wake"].get("sleep_modes") or {"display_off": {}}))
    source = {"id": entry.get("id"), "class": entry.get("class"), "modes": entry.get("modes") or [], "action": entry.get("action"),
              "level": entry.get("level", "edge"), "pull": entry.get("pull", "none")}
    label = f"{who}: wake source {source['id']!r}"
    if entry.get("part") and entry["part"] not in parts:
        return None, [f"{label}: rule 5: part {entry['part']!r} is not in the file (it has {sorted(parts)})"]
    source["pin"], why = _wake_source_pin(board, entry, parts)
    if why:
        return None, [f"{who}: {why}"]
    if set(source["modes"]) - modes:
        return None, [f"{label}: rule 1: modes {sorted(set(source['modes']) - modes)} are not in wake.sleep_modes"]
    problems = []
    if set(source["modes"]) & WAKE_SLEEP_MODES and ("level" not in entry or "pull" not in entry) and entry.get("class") in ("gpio", "touch"):
        problems.append(f"{label}: a source that wakes a sleeping panel states its level and pull")
    if entry.get("class") == "voice":
        problems += _wake_voice_problems(label, entry, parts)
    if source["pin"] in claims and entry.get("part") != "touch":
        return None, problems + [f"{label}: rule 8: GPIO {source['pin']} is {claims[source['pin']]}"]
    return source, problems


def wake_sources_of(board, target):
    """(sources, problems) of a board file's `wake:` block checked against its chip's target (the rules of HW-173 numbered as
    in boards/README.md). A source is the dict wake_add takes, with the pin resolved; a refused one is left out."""
    parts, registry = wake_parts(board), []
    problems = _wake_mode_problems(board, target, parts)
    claims = _wake_claims(board)
    for entry in board["wake"].get("sources") or []:
        source, found = _wake_entry(board, entry, parts, claims)
        problems += found
        status = wake_add(registry, target, source) if source else "ok"
        if status != "ok":
            problems.append(f"{board.get('id')}: wake source {source['id']!r}: {wake_message(status, target, source)}")
    return registry, problems


WAKE_LETTERS = {
    "class": {"gpio": "g", "touch": "t", "serial": "s", "network": "n", "expander": "x", "pmic": "m", "rtc_alarm": "r", "motion": "i", "presence": "p",
              "voice": "v", "ulp": "u", "touch_pad": "c"},
    "level": {"low": "l", "high": "h", "edge": "e"}, "pull": {"none": "n", "up": "u", "down": "d", "external": "x"},
    "mode": {"active": "a", "display_off": "o", "light": "l", "deep": "d", "hibernate": "h", "power_off_alarm": "p"},
    "action": {"consume_press": "c", "display_on": "d", "service_link": "s", "hold_awake": "h", "power_off": "p", "check_in": "k", "ignore": "i"},
}
WAKE_LINE_MAX = 96


def wake_token(board, entry, parts):
    """@req HW-173: one `wake:` source as the setup line's id.class.pin.level.pull.modes.action token (panel/main/wake_line.h). A level or pull the file
    leaves out (a source only read while awake) is edge and none."""
    who = f"{board.get('id')}: wake source {entry.get('id')!r}"
    if not re.fullmatch(r"[a-z0-9_]{1,8}", str(entry.get("id"))):
        raise SystemExit(f"{who}: an id is 1-8 of a-z, 0-9 and _")
    for field, words in (("class", "class"), ("level", "level"), ("pull", "pull"), ("action", "action")):
        if entry.get(field, {"level": "edge", "pull": "none"}.get(field)) not in WAKE_LETTERS[words]:
            raise SystemExit(f"{who}: {field} {entry.get(field)!r} is none of {', '.join(WAKE_LETTERS[words])}")
    if entry.get("part") and entry["part"] not in parts:
        raise SystemExit(f"{who}: part {entry['part']!r} is not in the file")
    pin, why = _wake_source_pin(board, entry, parts)
    modes = "".join(WAKE_LETTERS["mode"][mode] for mode in WAKE_MODES if mode in (entry.get("modes") or []))
    if why or not modes or len(modes) != len(set(entry["modes"])):
        raise SystemExit(f"{who}: {why or 'modes are some of ' + ', '.join(WAKE_LETTERS['mode'])}")
    return ".".join([entry["id"], WAKE_LETTERS["class"][entry["class"]], "-" if pin < 0 else str(pin), WAKE_LETTERS["level"][entry.get("level", "edge")],
                     WAKE_LETTERS["pull"][entry.get("pull", "none")], modes, WAKE_LETTERS["action"][entry["action"]]])


def wake_text(board):
    """@req HW-173: a board file's `wake:` sources as the setup line's `wake=` text, "" for a file without them (its keys wake deep sleep)."""
    parts = wake_parts(board)
    text = ",".join(wake_token(board, entry, parts) for entry in (board.get("wake") or {}).get("sources") or [])
    if len(text) > WAKE_LINE_MAX or len((board.get("wake") or {}).get("sources") or []) > WAKE_SOURCE_MAX:
        raise SystemExit(f"{board.get('id')}: the wake sources need {len(text)} bytes and at most {WAKE_SOURCE_MAX} sources; the line holds {WAKE_LINE_MAX}")
    return text


def wake_message(status, target, source):
    pads = {"pad_not_deep": ("deep_pads", "rule 2: GPIO {pin} is no deep-sleep wake pad of this chip; the pads that work are {pads}"),
            "pad_not_light": ("light_pads", "rule 3: GPIO {pin} is no valid pad for light sleep; the pads that work are {pads}")}
    if status in pads:
        key, text = pads[status]
        return text.format(pin=source["pin"], pads=wake_range_text(target[key]))
    rules = {"mode_not_wakeable": "rule 1: this chip cannot wake a {class} source from {modes}",
             "level_conflict": "rule 4: this chip has one wake level for all deep-sleep pads; another source has a different one",
             "pin_claimed": "rule 8: GPIO {pin} is another source's", "voice_mode": "rule 7: voice arms in display_off or active only",
             "action_not_allowed": "action {action} is beyond what a {class} source may do"}
    return rules.get(status, f"refused: {status}").format(pin=source.get("pin"), modes=sorted(source["modes"]), action=source.get("action"), **{"class": source.get("class")})


# --------------------------------------------------------------------------------------------- board-named code (HW-181)
# @req HW-181
# A board's differences are its board file's data. Under these roots a file, directory or top-level symbol named after a
# board, or a string literal that is a board's id, is refused unless it is in BOARD_CODE_TABLES, a
# generated header (CI-42) or a data file. Under a test directory only a board-named file is judged, and it passes as a
# fixture when it is a C header or Python module of constants: tests may name boards, behaviour files may not.

BOARD_CODE_ROOTS = ("components/board_io", "panel/main", "panel/test")
# The places code may select by board id, each with why. Adding one is the review HW-181 asks for: say here why
# board_io_init.c's table does not fit.
BOARD_CODE_TABLES = {
    "components/board_io/board_io_init.c": "HW-69's init-override table: a vendor's init sequence by board id and controller",
    "components/board_io/board_io_revision.c": "HW-90: one board name's production runs, told apart on the touch bus (before HW-181)",
    "components/board_io/board_io_st7701.c": "HW-31: an ST7701's 3-wire vendor init by board id (before HW-181)",
}
SOURCE_SUFFIXES = {".c", ".h", ".inc", ".cc", ".cpp", ".hpp", ".S", ".py", ".js", ".mjs", ".ts"}   # anything else is data
NATIVE_SUFFIXES = {".c", ".h", ".inc", ".cc", ".cpp", ".hpp"}
CHIP_WORDS = {"esp32", "s2", "s3", "c3", "c6", "p4"}   # an id's leading words that name no board on their own
SKIPPED_DIRECTORY = re.compile(r"build([._-].*)?|node_modules|__pycache__|\..*")   # build output (.gitignore) and dot directories
LITERAL_OR_COMMENT = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)
BEHAVIOUR_SYNTAX = re.compile(r"\b(?:if|else|for|while|do|switch|case|return|goto)\b|^[ \t]*#[ \t]*define[ \t]+\w+\("
                         r"|\b[A-Za-z_]\w*\s*\([^;{}]*\)\s*\{", re.M)
DECLARED_SYMBOL = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)|^(?:typedef\s+)?(?:struct|union|enum)\s+(\w+)|^\}\s*(\w+)\s*;"
                      r"|^(?![#}\s])[^;=({\[\n]*?\b([A-Za-z_]\w*)\s*[(\[=;]", re.M)


def name_words(text):
    """A name as its lower-case words: `TAB5_LINE`, `tab5-line.h` and `Tab5 line` are all tab5, line (and h)."""
    return [word for word in re.split(r"[^a-z0-9]+", str(text).lower()) if word]


def board_name_keys(board):
    """The word runs that name a board: its id, its aliases, and its id without the vendor and chip words in front while
    4 characters are left (`m5stack-tab5` is also `tab5`, `waveshare-p4-7b` also `p4_7b` but never `7b`)."""
    generic = set(name_words(board.get("vendor"))) | CHIP_WORDS
    words = name_words(board["id"])
    keys = {tuple(words)} | {tuple(name_words(alias)) for alias in board.get("aliases") or []}
    while len(words) > 1 and words[0] in generic and len("".join(words[1:])) >= 4:
        words = words[1:]
        keys.add(tuple(words))
    return keys


def board_named(words, keys):
    """The board whose key runs contiguously in `words`, as (id, key text), or None. `keys` is {key: id}."""
    for key, board in sorted(keys.items()):
        if any(tuple(words[at:at + len(key)]) == key for at in range(len(words) - len(key) + 1)):
            return board, "_".join(key)
    return None


def code_without_comments(text):
    """C text without its comments (their line breaks kept), each string and character literal emptied to ""."""
    return LITERAL_OR_COMMENT.sub(lambda match: '""' if match.group(0)[0] in "\"'" else " " + "\n" * match.group(0).count("\n"), text)


def string_literals(text):
    """The string literals of C text outside its comments, unescaped only of \\" and \\\\."""
    return [token[1:-1].replace('\\"', '"').replace("\\\\", "\\") for token in (match.group(0) for match in LITERAL_OR_COMMENT.finditer(text))
            if token[0] == '"']


def python_tree(text):
    try:
        return ast.parse(text)
    except SyntaxError:
        return None


def fixture_behaviour(path, text):
    """Why a board-named file under a test directory is no fixture, or None when it holds only constants: a C header (or .inc)
    of literal data, #defines without arguments and includes; a Python module of literal assignments and a docstring."""
    if path.suffix in (".h", ".inc"):
        code = code_without_comments(text)
        found = BEHAVIOUR_SYNTAX.search(code)
        return None if not found else f"`{' '.join(found.group(0).split())[:40]}` on line {code[:found.start()].count(chr(10)) + 1}"
    if path.suffix == ".py":
        tree = python_tree(text)
        if tree is None:
            return "it does not parse"
        for statement in tree.body:
            try:
                ast.literal_eval(statement.value if isinstance(statement, (ast.Assign, ast.AnnAssign, ast.Expr)) else statement)
            except (ValueError, TypeError, SyntaxError, RecursionError):
                return f"`{' '.join(ast.unparse(statement).split())[:40]}` on line {statement.lineno}"
        return None
    return f"it is a {path.suffix} file; a fixture is a .h or .py of constants, or a data file"


def top_level_symbols(path, text):
    """(name, line) of what a source file defines at file scope: C functions, variables, macros, types; Python defs and names."""
    if path.suffix in NATIVE_SUFFIXES:
        code = code_without_comments(text)
        return [(next(group for group in match.groups() if group), code[:match.start()].count("\n") + 1)
                for match in DECLARED_SYMBOL.finditer(code)]
    if path.suffix == ".py":
        tree = python_tree(text)
        statements = tree.body if tree else []
        named = [(statement.name, statement.lineno) for statement in statements
                 if isinstance(statement, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef))]
        return named + [(target.id, statement.lineno) for statement in statements if isinstance(statement, (ast.Assign, ast.AnnAssign))
                        for target in (statement.targets if isinstance(statement, ast.Assign) else [statement.target])
                        if isinstance(target, ast.Name)]
    return []


def id_literals(path, text):
    """The string literals of a C or Python source file."""
    if path.suffix in NATIVE_SUFFIXES:
        return string_literals(text)
    tree = python_tree(text) if path.suffix == ".py" else None
    return [node.value for node in ast.walk(tree) if isinstance(node, ast.Constant) and isinstance(node.value, str)] if tree else []


def board_code_files(root):
    """Every file under BOARD_CODE_ROOTS, relative to `root`, skipping build output and dot directories."""
    for top in BOARD_CODE_ROOTS:
        for directory, subdirectories, files in os.walk(Path(root) / top):
            subdirectories[:] = sorted(name for name in subdirectories if not SKIPPED_DIRECTORY.fullmatch(name))
            yield from (Path(directory, name).relative_to(root) for name in sorted(files))


BOARD_CODE_FIX = "Fix: state the difference as a field of boards/{board}.yml, read generically; a vendor init sequence is an entry in " \
                 "board_io_init.c's table (HW-69)"


def fixture_refusals(path, text, named):
    """The refusal of a board-named file under a test directory when it holds behaviour, else nothing."""
    why = fixture_behaviour(path, text)
    if not why:
        return []
    return [f"{path.as_posix()}: named after board {named[0]} ({named[1]}) and holds behaviour ({why}), so it is no fixture "
            f"(HW-181). Fix: keep only the board file's generated output here, as constants, and put the code "
            f"in a test named for what it tests"]


def selection_refusals(path, text, keys, ids):
    """The refusals for a top-level symbol named after a board and for a string literal that is a board's id."""
    where = path.as_posix()
    refusals = []
    for symbol, line in top_level_symbols(path, text):
        found = board_named(name_words(symbol), keys)
        if found:
            refusals.append(f"{where}:{line}: {symbol} is named after board {found[0]} ({found[1]}) (HW-181). " + BOARD_CODE_FIX.format(board=found[0]))
    for literal in sorted(set(id_literals(path, text)) & set(ids)):
        refusals.append(f"{where}: selects board {ids[literal]} by its id \"{literal}\" (HW-181). " + BOARD_CODE_FIX.format(board=ids[literal]))
    return refusals


def board_code_file_refusals(path, text, keys, ids):
    """The refusals of one source file under BOARD_CODE_ROOTS."""
    named = board_named(name_words(path.with_suffix("")), keys)
    if "test" in path.parts[:-1] or "tests" in path.parts[:-1]:
        return fixture_refusals(path, text, named) if named else []
    if named:
        return [f"{path.as_posix()}: named after board {named[0]} ({named[1]}); a board's differences are its board file's data "
                f"(HW-181). " + BOARD_CODE_FIX.format(board=named[0])]
    return selection_refusals(path, text, keys, ids)


def board_code_refusals(docs, root=ROOT):
    """@req HW-181: each file, directory, top-level symbol or board-id literal under BOARD_CODE_ROOTS that selects by board
    outside BOARD_CODE_TABLES, the generated headers (CI-42), data files and test fixtures, as a refusal line."""
    import setupfields
    keys = {key: board["id"] for board in docs for key in board_name_keys(board)}
    ids = {board["id"]: board["id"] for board in docs} | {alias: board["id"] for board in docs for alias in board.get("aliases") or []}
    generated = {path.relative_to(ROOT).as_posix() for path in (HOLD_OUT, PORTS_OUT, KEYS_OUT, setupfields.OUT, setupfields.SLOTS_OUT)}
    refusals = []
    for path in board_code_files(root):
        if path.as_posix() in BOARD_CODE_TABLES or path.as_posix() in generated or path.suffix not in SOURCE_SUFFIXES:
            continue
        refusals += board_code_file_refusals(path, (Path(root) / path).read_text(errors="replace"), keys, ids)
    return refusals


def refuse_board_code(docs, root=ROOT):
    """Stop generation on any board_code_refusals(), naming every one at once. @req HW-181"""
    refusals = board_code_refusals(docs, root)
    if refusals:
        raise SystemExit("\n".join(refusals))


def outputs():
    """Each header's path and text, from every board file that is not inert, once no code is named after a board (HW-181)."""
    docs = [doc for doc in (yaml.safe_load(path.read_text()) for path in sorted((ROOT / "boards").glob("*.yml"))) if not is_inert(doc)]
    refuse_board_code(docs)
    return {HOLD_OUT: hold_header(docs), PORTS_OUT: ports_header(docs), KEYS_OUT: keys_header(docs)}


def main():
    from firmware_headers import write_changed
    changed = [path for path, text in outputs().items() if write_changed(path, text)]
    print(f"boardgen: {len(changed)} of 3 headers written")
    return 0


if __name__ == "__main__":
    if {"-h", "--help"} & set(sys.argv[1:]):
        print(__doc__.strip() + "\n\nusage: boardgen.py   write the four headers (the panel's image build runs tools/firmware_headers.py)")
        sys.exit(0)
    sys.exit(main())
