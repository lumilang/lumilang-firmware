#!/usr/bin/env python3
# @req HW-1
"""
Generate probe/main/board_profiles.h from boards/*.yml.

Boards are data. The probe must not carry a hand-written copy of a pin map
that can drift from the board file — it gets the table generated, so
correcting a board stays an edit in one place.

A field nobody has sourced is written `unknown` in the YAML and becomes
PIN_UNKNOWN (-1) here. The probe skips any profile whose required pins are
unknown rather than driving a guessed GPIO, which is the whole safety
property: we only ever drive pins someone actually looked up.
"""
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "probe" / "main" / "board_profiles.h"
HOLD_OUT = ROOT / "panel" / "main" / "board_hold.h"
ENV_OUT = ROOT / "panel" / "main" / "board_env.h"
PORTS_OUT = ROOT / "panel" / "main" / "board_ports.h"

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


OWN_ALIAS = {False: "verified from schematic", True: "board file, unverified"}


def key_gpios(board):
    """@req HW-42. The GPIOs of a board's `keys:` in role-set order, for the setup line and NVS (the panel picks its
    scheme from how many there are, panel/main/keyscheme.h); none for an encoder board, whose driver is not built."""
    buses = board.get("buses") or {}
    if buses.get("encoder"):
        return []
    return [pin(buses.get(k.get("pin"))) for k in board.get("keys") or []]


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


def candidate_row(cid, aliases, controller, bus, w, h, sig, data, dw,
                  init, rotation_flags, power=(PIN_UNKNOWN, PIN_UNKNOWN)):
    """One PROBE_CANDIDATES row. Both callers build the same struct from
    differently shaped sources, so the literal lives here once."""
    return "    {%s, %s, %s, %s, %d, %d, {%s}, {%s}, %d, {%s}, %s, {%d, %d}}," % (
        c_str(cid), c_str(aliases), c_str(controller), bus, w, h,
        ", ".join(str(v) for v in sig), ", ".join(str(v) for v in data), dw,
        init, ", ".join("true" if flag else "false" for flag in rotation_flags), *power)


LEVELS = {"high": 1, "low": 0}
# The probe's tables are built from the corpus as it stood when ranking moved to the API: they do not grow, and go
# with the tables. The live corpus (boards/reference/) feeds the API. @req HW-82
PROBE_CORPUS = ROOT / "probe" / "main" / "board_profiles_corpus.yaml"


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


def native_power_enables(entry):
    """A reference entry's power enables that are GPIOs, as (pin, level); level -1 where no source says. @req HW-78"""
    return [(enable["pin"], LEVELS.get(enable.get("level"), -1)) for enable in entry.get("power_enable") or []]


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
    """@req HW-70. The wiring triple and the mounting degrees: `rotation: 180`, or the triple with `degrees:`."""
    stated = panel.get("rotation") or {}
    plain = isinstance(stated, int) and not isinstance(stated, bool)
    wiring, degrees = ({}, stated) if plain else (stated, stated.get("degrees", 0))
    if degrees not in (0, 90, 180, 270) or isinstance(degrees, bool):
        raise SystemExit(f"panel.rotation must be 0, 90, 180 or 270 degrees, got {degrees!r}")
    return wiring, degrees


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


def bus_pins(bus, v):
    """{sd: {cs: 1, ...}}, {battery_sense: 17} or a header's list of pins."""
    if isinstance(v, dict):
        return [(f"{bus}_{key}", pin(value)) for key, value in v.items() if key not in BUS_FLAGS]
    return [(bus, pin(x)) for x in as_list(v)]


def hold_pins(b):
    """hold: {lora_power: {gpio: 47, level: low}} - GPIOs the panel holds from boot. @req HW-23"""
    return [("hold_" + k, pin(v.get("gpio"))) for k, v in (b.get("hold") or {}).items()]


def coprocessor_pins(b):
    """coprocessor: {pins: {cmd: 19, ...}} - the P4's C6 link."""
    pins = (b.get("coprocessor") or {}).get("pins") or {}
    return [("coproc_" + k, pin(x)) for k, x in pins.items()]


def panel_pins_used(pins):
    """The panel's pins by role: the data bus and the init bus are lists of them; an init bus on the io_expander
    (`init_spi: expander`, HW-89) uses no GPIO."""
    out = []
    for role, v in pins.items():
        if role == "data" and isinstance(v, list):
            out += [("data", pin(x)) for x in v]
        elif role == "init_spi":
            out += [("init_" + line, pin(value)) for line, value in v.items()] if isinstance(v, dict) else []
        elif role != "backlight_active":
            out.append((role, pin(v)))
    return out


def collect_used(b):
    """Every GPIO the board file accounts for, by role.

    Only pins from places that actually name pins — not every integer in the
    file, or a panel width becomes a GPIO. Returns [(role, pin), ...].
    """
    panel, touch = b.get("panel", {}) or {}, b.get("touch", {}) or {}
    out = panel_pins_used(panel.get("pins", {}) or {})

    for role, v in (touch.get("pins", {}) or {}).items():
        out.append(("touch_" + role, pin(v)))

    # buses: {sd: {cs: 1, ...}} or {battery_sense: 17}
    for bus, v in (b.get("buses", {}) or {}).items():
        out += bus_pins(bus, v)

    out += coprocessor_pins(b) + hold_pins(b)

    for rev in b.get("revisions", []) or []:
        for k, v in rev.items():
            if k.startswith("touch_") and isinstance(v, int):
                out.append((k, pin(v)))

    return [(r, p) for r, p in out if p >= 0]


# A board file can be inert: present in the tree, commented out, and read by
# nothing. That is a deliberate state rather than an accident, and it is what
# the dis* files are in - the argument for it is written in their own headers,
# and it comes down to a board file being an answer key. A probe handed the
# answer tells you nothing about whether it could have found it.
#
# The convention has to live somewhere rather than in each reader's head, so
# it lives here and in the two other readers of boards/*.yml: a file whose
# YAML document is empty, or that states no `id`, is inert and is skipped with
# a line saying so. Empty is the case that matters - a file that is entirely
# comments loads as None, not as an empty mapping, and every reader that did
# not expect that would have fallen over on the first attribute it asked for.
def is_inert(doc):
    return not doc or not doc.get("id")


# The second state keeps the inert files' concern and drops their cost: a board
# the panel drives and the page offers, whose file is still kept from the
# probe. `probe: answer_key` leaves it out of every table the probe scores
# against (PROBE_BOARDS, PROBE_CANDIDATES, PROBE_PIN_FREQ), so the corpus
# entries it would have stood in for stay in the pool, and writes it to
# PROBE_ANSWER_KEYS instead, under #ifdef PROBE_ANSWER_KEYS, which no firmware
# build defines and the host backtest does: the truth a run is scored against.
def is_answer_key(doc):
    v = (doc or {}).get("probe")
    if v not in (None, "answer_key"):
        raise SystemExit(f"{doc.get('id')}: probe must be answer_key or absent, got {v!r}")
    return v == "answer_key"


def hold_header(docs):
    """panel/main/board_hold.h: GPIOs a board file says to hold at a level from boot (`hold:`), and a refusal of a
    malformed `power_enable`, its successor that the setup line carries, and of the other setup-line parts a board
    file states: expander holds and pull-up releases, a coprocessor's pins. @req HW-23 @req HW-83 @req HW-88"""
    for board in docs:
        power_enable_text(board)
        expander_hold_text(board)
        expander_pull_up(board.get("io_expander") or {})
        sdio_pins(board)
    holds = [(b["id"], k, v) for b in docs for k, v in (b.get("hold") or {}).items()]
    L = ["/* Generated by tools/boardgen.py from the board files' `hold:` - do not edit. @req HW-23 */",
         "#pragma once", "",
         "typedef struct { const char *board; int gpio; int level; const char *why; } board_hold_t;", "",
         "static const board_hold_t BOARD_HOLDS[] = {"]
    for bid, name, v in holds:
        L.append("    {%s, %d, %d, %s}," % (c_str(bid), pin(v["gpio"]), 1 if v["level"] == "high" else 0, c_str(name)))
    L += ["    {0, -1, 0, 0},", "};", ""]
    return "\n".join(L)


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
    """(address, pin, level) of one expander_hold entry, None for one that is not a 7-bit "0x.." address, a pin 0-15
    and high or low. @req HW-67"""
    if not isinstance(entry, dict) or not str(entry.get("addr", "")).lower().startswith("0x"):
        return None
    try:
        address = int(str(entry["addr"]), 16)
    except ValueError:
        return None
    pin, level = entry.get("pin"), LEVELS.get(entry.get("level"))
    usable = 0x08 <= address <= 0x77 and type(pin) is int and 0 <= pin <= 15 and level is not None
    return (address, pin, level) if usable else None


def expander_hold_text(board):
    """@req HW-67: `expander_hold: [{addr, pin, level}]` as `exhold=`'s text, "" for none. Refused unless 1-4 holds,
    each address and pin once, on a board with an io_expander (its chip and bus)."""
    entries = board.get("expander_hold") or []
    holds = [hold_entry(entry) for entry in entries]
    if entries and (not board.get("io_expander") or None in holds or len(holds) > 4
                    or len({hold[:2] for hold in holds}) != len(holds)):
        raise SystemExit(f"{board.get('id')}: expander_hold is 1-4 {{addr: \"0x08\"-\"0x77\", pin: 0-15, "
                         f"level: high|low}} on a board with an io_expander; got {entries!r}")
    return ",".join(f"0x{address:02x}:{pin}:{level}" for address, pin, level in holds)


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


def env_rows(b):
    """sensors: entries with `driver: aht20` - what the panel reads from this board. @req HW-47"""
    out, buses = [], check_i2c(b)
    for s in b.get("sensors") or []:
        if s.get("driver") is None:
            continue
        sda, scl = buses[s["bus"]]
        pw = s.get("power") or {}
        if s["driver"] != "aht20" or not isinstance(pw.get("gpio"), int):
            raise SystemExit(f"{b['id']}: sensor {s.get('chip')} needs driver aht20 and power.gpio")
        out.append((b["id"], pin(sda), pin(scl), int(str(s["addr"]), 0), pin(pw["gpio"]),
                    1 if pw.get("level", "high") == "high" else 0, b["mcu"]["chip"]))
    return out


def env_header(docs):
    """panel/main/board_env.h: the sensor a board file declares and the panel reads (`sensors:` with a `driver`). @req HW-47"""
    rows = [r for b in docs for r in env_rows(b)]
    chips = sorted({"CONFIG_IDF_TARGET_" + r[6].replace("-", "") for r in rows})
    L = ["/* Generated by tools/boardgen.py from the board files' `sensors:` - do not edit. @req HW-47 */",
         "#pragma once", "",
         "/* Targets with a row: any other compiles the sensor module out. @req HW-48 */",
         "#define PANEL_ENV_TARGETS (%s)" % (" || ".join(chips) or "0"), "",
         "typedef struct { const char *board; int sda, scl, addr, power, power_level; } board_env_t;", "",
         "static const board_env_t BOARD_ENV[] = {"]
    for bid, sda, scl, addr, pw, lvl, _ in rows:
        L.append("    {%s, %d, %d, 0x%02x, %d, %d}," % (c_str(bid), sda, scl, addr, pw, lvl))
    L += ["    {0, -1, -1, 0, -1, 0},", "};", ""]
    return "\n".join(L)


# The console UART0's TX/RX and the USB-Serial-JTAG D-/D+ per chip (ESP-IDF soc/<chip>/include/soc/*_pins.h). @req HW-58
CONSOLE_PINS = {"ESP32": {1, 3}, "ESP32-S2": {43, 44}, "ESP32-S3": {43, 44, 19, 20}, "ESP32-C3": {21, 20, 18, 19},
                "ESP32-C6": {16, 17, 12, 13}, "ESP32-P4": {37, 38, 24, 25}}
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
    UART (tx, rx), one UART at most."""
    i2c, parts, out = check_i2c(board), i2c_parts(board), []
    for name, entry in (board.get("buses") or {}).items():
        if not isinstance(entry, dict) or not entry.get("plugins"):
            continue
        index = sum(1 for kind, *_ in out if kind == ("i2c" if name in i2c else "uart"))
        if name in i2c:
            out.append(("i2c", index, *i2c[name], i2c_port(board, name, entry, i2c[name], parts)))
        elif isinstance(entry.get("tx"), int) and isinstance(entry.get("rx"), int):
            if index:
                raise SystemExit(f"{board['id']}: UART {name!r} is a second plugin UART; plugins get one. Fix: drop one")
            out.append(("uart", 0, *uart_port(board, name, entry), []))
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


def write_all(outputs):
    for out, want in outputs:
        out.write_text(want)


def fresh(outputs):
    """--check: every generated file already holds what this run would write."""
    stale = [out.name for out, want in outputs if (out.read_text() if out.exists() else "") != want]
    for name in stale:
        print(f"{name} is stale — run tools/boardgen.py", file=sys.stderr)
    if not stale:
        print(", ".join(out.name for out, _ in outputs) + " up to date")
    return 1 if stale else 0


def board_row(a, b):
    """One probe_board_t initialiser: PROBE_BOARDS and PROBE_ANSWER_KEYS share it."""
    bus = {"spi": "BUS_SPI", "i80": "BUS_I80", "parallel": "BUS_I80",
           "rgb": "BUS_RGB", "mipi_dsi": "BUS_DSI"}.get(b["bus"], "BUS_UNKNOWN")
    sig = b["sig"] or ", ".join([str(PIN_UNKNOWN)] * 8)
    # pad signal list to 8 (the 8th is busy, EPD-only - see @req HW-23)
    n = len(sig.split(","))
    if n < 8:
        sig += "".join([", %d" % PIN_UNKNOWN] * (8 - n))
    a("    {")
    a("        .id = %s, .name = %s," % (c_str(b["id"]), c_str(b["name"])))
    a("        .bus = %s, .controller = %s," % (bus, c_str(b["controller"])))
    a("        .width = %d, .height = %d," % (b["w"], b["h"]))
    a("        .width_mm = %d, .height_mm = %d, .diagonal_mm = %d," % (
        b["width_mm"], b["height_mm"], b["diagonal_mm"]))
    a("        .shape = %s," % c_str(b["shape"]))
    a("        .sig = {%s}," % sig)
    a("        .data = {%s}," % ", ".join(str(x) for x in b["data"]))
    a("        .data_width = %d," % b["dwidth"])
    a("        .backlight_active_low = %s," % ("true" if b["bl_active_low"] else "false"))
    a("        .swap_xy = %s, .mirror_x = %s, .mirror_y = %s, .rotation = %d," % (
        *("true" if b["rot"].get(flag) else "false" for flag in ("swap_xy", "mirror_x", "mirror_y")), b["mount"]))
    a("        .touch_controller = %s, .touch_addr = %s," % (
        c_str(b["touch_ctrl"]), c_str(b["touch_addr"])))
    a("        .touch = {%s}," % b["touch"])
    a("        .in_use = {%s}," % ", ".join(
        str(x) for x in sorted({p for _, p in b["used"]})))
    a("        .in_use_n = %d," % len({p for _, p in b["used"]}))
    a("    },")


def first_power_enable(entry):
    """The candidate's power_enable slot: its first native one, or none."""
    return (native_power_enables(entry) or [(PIN_UNKNOWN, PIN_UNKNOWN)])[0]


def power_enables_table(emit, corpus_path):
    """PROBE_POWER_ENABLES: every distinct native power enable, most boards first - the rail measurement's first candidates. @req HW-79"""
    seen = {}
    corpus = yaml.safe_load(corpus_path.read_text()) if corpus_path.exists() else {}
    for entry in (corpus or {}).get("boards", []):
        for enable in native_power_enables(entry):
            row = seen.setdefault(enable, [0, set()])
            row[0] += 1
            row[1].add(entry.get("mcu") or "unknown")
    emit("")
    emit("/* Native power enables named by the reference set, most boards first. @req HW-79 */")
    emit("typedef struct { int8_t pin, level; uint8_t boards; const char *mcus; } probe_power_enable_t;")
    emit("")
    emit("static const probe_power_enable_t PROBE_POWER_ENABLES[] = {")
    for (pin_number, level), (boards, chip_names) in sorted(seen.items(), key=lambda item: (-item[1][0], item[0])):
        emit("    {%d, %d, %d, %s}," % (pin_number, level, boards, c_str("/".join(sorted(chip_names)))))
    if not seen:
        emit("    {-1, -1, 0, \"\"},   /* C has no empty initialiser list; the count below is 0 */")
    emit("};")
    emit("")
    emit("#define PROBE_POWER_ENABLE_COUNT %d" % len(seen))
    return len(seen)


def main():
    boards = []
    keys = []
    docs = []
    for p in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(p.read_text())
        if is_inert(b):
            print(f"  {p.name}: inert (commented out) - not generated")
            continue
        answer_key = is_answer_key(b)
        panel = b.get("panel", {}) or {}
        touch = b.get("touch", {}) or {}
        ppins = panel.get("pins", {}) or {}
        tpins = touch.get("pins", {}) or {}
        bus = panel.get("interface", "unknown")

        names = BUS_PINS.get(bus)
        sig = emit_pins(names, ppins) if names else None

        dpins, dwidth = data_bus(ppins)
        docs.append(b)
        (keys if answer_key else boards).append({
            "used": collect_used(b),
            "id": b["id"],
            "name": b.get("name", b["id"]),
            "bus": bus,
            "controller": controller_of(panel), "unverified": bool(panel.get("unverified")),
            "w": panel.get("width", 0),
            "h": panel.get("height", 0),
            "sig": sig,
            "data": dpins,
            "dwidth": dwidth,
            "pins": ppins,
            "width_mm": mm(panel.get("width_mm")),
            "height_mm": mm(panel.get("height_mm")),
            "diagonal_mm": mm(panel.get("diagonal_mm")),
            "shape": shape_of(panel.get("shape")),
            "bl_active_low": bool(ppins.get("backlight_active") == "low"),
            "rot": rotation_of(panel)[0], "mount": rotation_of(panel)[1],
            "touch_ctrl": touch.get("controller", "unknown"),
            "touch_addr": touch.get("addr", "0x00"),
            "touch": emit_pins(TOUCH_PINS, tpins),
        })

    L = []
    a = L.append
    a("/* Generated by tools/boardgen.py from the board files — do not edit. */")
    a("/* @req HW-1 */")
    a("#pragma once")
    a("")
    a("#include <stdbool.h>")
    # stdint, so the header also compiles on a host - the simulation in
    # probe/test reads this corpus without an ESP-IDF in sight.
    a("#include <stdint.h>")
    a("#include <stddef.h>")
    a("")
    a("#define PIN_UNKNOWN (-1)  /* nobody has sourced it - do not drive */")
    a("#define PIN_NONE    (-2)  /* sourced, not wired - pass -1 to esp_lcd */")
    a("#define PIN_OFFCHIP (-3)  /* sourced, behind an IO expander - not a GPIO */")
    a("")
    a("typedef enum { BUS_UNKNOWN, BUS_SPI, BUS_I80, BUS_RGB, BUS_DSI } probe_bus_t;")
    a("")
    a("typedef struct probe_board_s {")
    a("    const char *id;")
    a("    const char *name;")
    a("    probe_bus_t bus;")
    a("    const char *controller;")
    a("    int width, height;")
    a("    /* The panel's physics, which nothing can derive from the pixel")
    a("     * count above: width_mm/height_mm are the active area and win")
    a("     * where they are stated, diagonal_mm is what a board whose glass")
    a("     * nobody documents can honestly say, and shape is \"rect\",")
    a("     * \"round\" or \"\" for a board that never said. 0 and \"\" travel")
    a("     * to panel_config_t as a board with no stated physics, which")
    a("     * panel_dpi() and panel_shape() announce rather than assume. */")
    a("    /* @req HW-11 */")
    a("    int width_mm, height_mm, diagonal_mm;")
    a("    const char *shape;")
    a("    /* SPI: sck mosi miso cs dc rst bl busy | I80: wr rd dc cs rst bl")
    a("     * RGB: de vsync hsync pclk bl - busy is EPD-only, -1 elsewhere. @req HW-23 */")
    a("    int sig[8];")
    a("    int data[16];")
    a("    int data_width;")
    a("    bool backlight_active_low;")
    a("    bool swap_xy, mirror_x, mirror_y;\n    int rotation;   /* @req HW-70: degrees mounted turned */")
    a("    const char *touch_controller;")
    a("    const char *touch_addr;")
    a("    int touch[4];   /* sda scl int rst */")
    a("    int in_use[40]; /* every GPIO this board file accounts for */")
    a("    int in_use_n;")
    a("} probe_board_t;")
    a("")
    a("static const probe_board_t PROBE_BOARDS[] = {")
    for b in boards:
        board_row(a, b)
    a("};")
    a("")
    a("#define PROBE_BOARD_COUNT %d" % len(boards))
    a("")
    a("/* Board files marked `probe: answer_key` (tools/boardgen.py): driven by")
    a(" * the panel, kept out of every table above and below, and here only for")
    a(" * a build that defines PROBE_ANSWER_KEYS - the host backtest, never the")
    a(" * probe firmware. */")
    a("#ifdef PROBE_ANSWER_KEYS")
    if keys:                     # C has no empty initialiser list
        a("static const probe_board_t PROBE_ANSWER_KEY_BOARDS[] = {")
        for b in keys:
            board_row(a, b)
        a("};")
        a("")
    a("#define PROBE_ANSWER_KEY_COUNT %d" % len(keys))
    a("#endif")
    a("")

    # How often each pin is used for each role. The boards we own are only
    # three, which is not evidence, so this also counts a reference set
    # harvested from other projects (boards/reference/). Counting is by
    # distinct *wiring* rather than by SKU: the same board ships under several
    # names, and letting each name vote measures rebadging, not popularity.
    freq = {}
    for b in boards:
        for role, pn in b["used"]:
            freq.setdefault(role, {}).setdefault(pn, 0)
            freq[role][pn] += 1

    n_ref = 0
    ref_path = PROBE_CORPUS   # namecheck: ok the existing name, only re-pointed
    if ref_path.exists():
        seen = set()
        for rb in (yaml.safe_load(ref_path.read_text()) or {}).get("boards", []):
            pins_, touch = rb.get("pins") or {}, rb.get("touch") or {}
            roles = []
            for k, v in pins_.items():
                if k == "data" and isinstance(v, list):
                    roles += [("data", x) for x in v if isinstance(x, int)]
                elif isinstance(v, int):
                    roles.append((k, v))
            for k, v in touch.items():
                if isinstance(v, int):
                    roles.append(("touch_" + k, v))
            # -1 means "this source says the signal is unused" - a fact, but
            # not a pin, so it must not vote for GPIO 0 or anything else.
            roles = [(r, pn) for r, pn in roles if 0 <= pn <= 48]
            if not roles:
                continue
            key = tuple(sorted(roles))
            if key in seen:
                continue
            seen.add(key)
            n_ref += 1
            for role, pn in roles:
                freq.setdefault(role, {}).setdefault(pn, 0)
                freq[role][pn] += 1
    a("/* Pin frequency by role. Counted across the board files here plus the")
    a(" * harvested reference set, deduplicated by distinct wiring. The probe")
    a(" * reports the sample size with every suggestion it makes. */")
    a("typedef struct { const char *role; int pin; int count; } probe_pin_freq_t;")
    a("")
    a("static const probe_pin_freq_t PROBE_PIN_FREQ[] = {")
    rows = 0
    for role in sorted(freq):
        # Only the plausible few per role: past a dozen it is a long tail of
        # one-offs, and a suggestion list nobody reads to the end is noise.
        for pn, n in sorted(freq[role].items(), key=lambda kv: (-kv[1], kv[0]))[:12]:
            a('    {"%s", %d, %d},' % (role, pn, n))
            rows += 1
    a("};")
    a("")
    a("#define PROBE_PIN_FREQ_COUNT %d" % rows)
    a("")

    # Boards the probe can *recognise* from what it can observe without
    # driving anything: the touch bus and its address. Aliases are the point -
    # one wiring ships under many names, and naming all of them is more
    # honest than picking whichever the harvester happened to sort first.
    a("/* Reference boards identifiable from an I2C touch bus alone. */")
    a("typedef struct {")
    a("    const char *id, *aliases, *mcu, *touch;")
    a("    int sda, scl;")
    a("} probe_ref_board_t;")
    a("")
    a("static const probe_ref_board_t PROBE_REF[] = {")
    nref_rows = 0
    if ref_path.exists():
        by_bus = {}
        for rb in (yaml.safe_load(ref_path.read_text()) or {}).get("boards", []):
            t = rb.get("touch") or {}
            sda, scl = t.get("sda"), t.get("scl")
            if not isinstance(sda, int) or not isinstance(scl, int):
                continue
            if not (0 <= sda <= 48 and 0 <= scl <= 48):
                continue
            key = (sda, scl, t.get("controller", "?"))
            by_bus.setdefault(key, []).append(rb)
        for (sda, scl, ctrl), group in sorted(by_bus.items()):
            # Every name this wiring is sold under, the entry's own aliases
            # included, so a match can list them all.
            names = []
            for rb in group:
                names.append(rb["id"])
                al = rb.get("aliases") or []
                names += [a_ for a_ in al if isinstance(a_, str)]
            names = sorted(set(names))
            mcus = sorted({rb.get("mcu") for rb in group if rb.get("mcu")})
            a("    {%s, %s, %s, %s, %d, %d}," % (
                c_str(names[0]), c_str(", ".join(names[1:])[:180]),
                c_str("/".join(mcus)[:40] or "unknown"), c_str(ctrl), sda, scl))
            nref_rows += 1
    a("};")
    a("")
    a("#define PROBE_REF_COUNT %d" % nref_rows)
    a("")

    # The four pins that make an RGB panel scan, counted across the reference
    # set.
    #
    # An RGB panel is a shift register with a row driver. pclk, hsync, vsync
    # and DE are what make it scan at all; the sixteen colour lines only decide
    # what appears once it is scanning. So those four are worth counting as a
    # *tuple* rather than per role - a board's four are wired together, and the
    # combination is what has to be right before anything can be seen.
    #
    # Measured on the corpus: 42 RGB boards, all four pins recorded on every
    # one, and only 16 distinct tuples. Four of them cover 30 boards. And the
    # tuple very nearly determines the colour bus too - 14 of the 15 tuples
    # that have a data bus at all have a data *set* of exactly sixteen pins
    # across every board that names them, covering 34 of the 39 complete
    # entries. Within a tuple what varies is the order, which is a question the
    # stripe pattern answers in one draw.
    #
    # `data` is written in the order the commonest complete map behind the
    # tuple uses, so index 0-7 is that map's low byte and 8-15 its high byte.
    # Pins only other maps use are appended. The order matters because the
    # scan test pulls one byte up and the other down: on RGB565 that is a blue
    # against a yellow rather than a bright against a dark, and a backlight
    # cannot change hue.
    rgbctl = {}
    if ref_path.exists():
        for rb in (yaml.safe_load(ref_path.read_text()) or {}).get("boards", []):
            if (rb.get("panel") or {}).get("bus") != "rgb":
                continue
            pn = rb.get("pins") or {}
            key = tuple(pn.get(k) if isinstance(pn.get(k), int) else PIN_UNKNOWN
                        for k in ("pclk", "de", "hsync", "vsync"))
            e = rgbctl.setdefault(key, {"n": 0, "orders": {}, "sizes": {}})
            e["n"] += 1
            data = tuple(x for x in (pn.get("data") or []) if isinstance(x, int)
                         and 0 <= x <= 48)
            if len(data) == 16:
                e["orders"][data] = e["orders"].get(data, 0) + 1
            elif data:
                e["orders"].setdefault(data, 0)
            pa = rb.get("panel") or {}
            if isinstance(pa.get("width"), int) and isinstance(pa.get("height"), int):
                sz = (pa["width"], pa["height"])
                e["sizes"][sz] = e["sizes"].get(sz, 0) + 1
    a("/* The four pins that make an RGB panel scan, as tuples, most seen")
    a(" * first. Counted across the reference set: 16 tuples over 42 boards,")
    a(" * four of which cover 30. `data` is every pin any board behind the")
    a(" * tuple uses as a colour line, written in the commonest map's own")
    a(" * order so the two halves are the two bytes of the bus. */")
    a("typedef struct {")
    a("    int8_t pclk, de, hsync, vsync;")
    a("    int16_t width, height;   /* the commonest panel size behind it */")
    a("    uint8_t boards;          /* corpus entries naming this tuple */")
    a("    uint8_t n_data;")
    a("    int8_t data[20];")
    a("} probe_rgb_control_t;")
    a("")
    a("static const probe_rgb_control_t PROBE_RGB_CONTROL[] = {")
    # Most seen first, and ties broken by how many pins the tuple shares with
    # the ones already ahead of it. That is not cosmetic: the corpus's top two
    # tuples differ only in DE and VSYNC being swapped, and a board this table
    # does not contain is far likelier to be a variant of one it does - a pin
    # or two moved - than a wholly new wiring. Trying the near neighbour next
    # is therefore the cheapest question available after a "nothing".
    order, remaining, placed = [], dict(rgbctl), set()
    while remaining:
        key = max(remaining,
                  key=lambda k: (remaining[k]["n"],
                                 len(set(k) & placed),
                                 tuple(-v for v in k)))
        order.append((key, remaining.pop(key)))
        placed |= {v for v in key if v >= 0}
    nctl = 0
    for key, e in order:
        best = max(e["orders"].items(), key=lambda kv: (kv[1], -len(kv[0])),
                   default=((), 0))[0] if e["orders"] else ()
        data = list(best)
        for order in e["orders"]:
            for x in order:
                if x not in data:
                    data.append(x)
        data = data[:20]
        sz = max(e["sizes"].items(), key=lambda kv: (kv[1], kv[0]))[0] \
            if e["sizes"] else (0, 0)
        a("    {%d, %d, %d, %d, %d, %d, %d, %d, {%s}}," % (
            key[0], key[1], key[2], key[3], sz[0], sz[1], e["n"], len(data),
            ", ".join(str(x) for x in (data + [PIN_UNKNOWN] * 20)[:20])))
        nctl += 1
    a("};")
    a("")
    a("#define PROBE_RGB_CONTROL_COUNT %d" % nctl)
    a("")

    # Pin maps the probe can actually *try* on a board that is in no board
    # file. Deduplicated by wiring, because trying the same map twice under
    # two names wastes the operator's attention, which is the scarce resource.
    a("/* Candidate pin maps for a board we do not have. Lean on purpose: this")
    a(" * is the table that makes discovery finite - blind, an ordered 16-pin")
    a(" * bus out of ~30 usable GPIOs is 3e21 possibilities. */")
    a("typedef struct probe_candidate_s {")
    a("    const char *id, *aliases, *controller;")
    a("    uint8_t bus;\n    int16_t width, height;")
    a("    int8_t sig[8];      /* same layout as probe_board_t */")
    a("    int8_t data[16];\n    uint8_t data_width;")
    a("    /* cs, sck, mosi of the controller's 3-wire init bus. @req HW-24 */")
    a("    int8_t init_spi[3];")
    a("    bool swap_xy, mirror_x, mirror_y;")
    a("    int8_t power_enable[2];   /* pin, level (1 high, 0 low, -1 unsourced); pin -1: none. @req HW-78 */")
    a("} probe_candidate_t;")
    a("")
    a("static const probe_candidate_t PROBE_CANDIDATES[] = {")
    ncand = 0
    own_wirings = set()
    # The boards we own go in the same pool as everything else. Their pin maps
    # are schematic-verified so they are worth trusting more, but the probe
    # must not be told which board is on the desk - finding that out is the
    # entire job.
    for b in boards:
        if b["bus"] not in ("spi", "i80", "parallel", "rgb"):
            continue
        sig = [int(v) for v in (b["sig"] or "").split(",")] if b["sig"] else []
        sig += [PIN_UNKNOWN] * (8 - len(sig))
        a(candidate_row(
            b["id"], OWN_ALIAS[b["unverified"]], b["controller"],
            {"spi": "BUS_SPI", "i80": "BUS_I80", "parallel": "BUS_I80",
             "rgb": "BUS_RGB"}[b["bus"]],
            b["w"], b["h"], sig[:8], b["data"], b["dwidth"],
            init_spi(b.get("pins")),
            [b["rot"].get(k) for k in ("swap_xy", "mirror_x", "mirror_y")]))
        norm = lambda v: -1 if v < 0 else v
        own_wirings.add((
            {"spi": "spi", "i80": "i80", "parallel": "i80", "rgb": "rgb"}[b["bus"]],
            tuple(norm(v) for v in sig[:8]),
            tuple(x for x in b["data"] if x >= 0)))
        ncand += 1
    if ref_path.exists():
        seen_w = {}
        for rb in (yaml.safe_load(ref_path.read_text()) or {}).get("boards", []):
            panel = rb.get("panel") or {}
            bus = panel.get("bus")
            pn = rb.get("pins") or {}
            if bus == "spi":
                order = ["sck", "mosi", "miso", "cs", "dc", "rst", "backlight", "busy"]
            elif bus == "i80":
                order = ["wr", "rd", "dc", "cs", "rst", "backlight"]
            elif bus == "rgb":
                order = ["de", "vsync", "hsync", "pclk", "backlight"]
            else:
                continue
            sig = [pin(pn.get(k)) if isinstance(pn.get(k), int) else PIN_UNKNOWN
                   for k in order]
            sig += [PIN_UNKNOWN] * (8 - len(sig))
            data = [pin(x) for x in (pn.get("data") or []) if isinstance(x, int)]
            data = [x for x in data if x >= 0]
            # A map with no signals at all cannot be tried.
            if all(v == PIN_UNKNOWN for v in sig) and not data:
                continue
            key = (bus, tuple(sig), tuple(data))
            # Several of our own boards are also in the harvested corpus.
            # Offering the same wiring twice spends a question to learn
            # nothing, so the verified copy stands for both.
            if (bus, tuple(-1 if v < 0 else v for v in sig),
                    tuple(x for x in data if x >= 0)) in own_wirings:
                continue
            if key in seen_w:
                seen_w[key].append(rb["id"])
                continue
            seen_w[key] = [rb["id"]]
            names = [a_ for a_ in (rb.get("aliases") or []) if isinstance(a_, str)]
            a(candidate_row(
                rb["id"], ", ".join(names)[:120],
                panel.get("controller") or "unknown",
                {"spi": "BUS_SPI", "i80": "BUS_I80", "rgb": "BUS_RGB"}[bus],
                panel.get("width") or 0, panel.get("height") or 0, sig,
                (data + [PIN_UNKNOWN] * 16)[:16], len(data), init_spi(pn),
                [False, False, False], first_power_enable(rb)))
            ncand += 1
    a("};")
    a("")
    a("#define PROBE_CANDIDATE_COUNT %d" % ncand)
    power_count = power_enables_table(a, ref_path)
    a("#define PROBE_BOARD_SAMPLE   %d" % (len(boards) + n_ref))
    text = "\n".join(L) + "\n"

    extra = [(HOLD_OUT, hold_header(docs)), (ENV_OUT, env_header(docs)), (PORTS_OUT, ports_header(docs))]
    if "--check" in sys.argv:
        return fresh(((OUT, text), *extra))

    write_all(((OUT, text), *extra))
    print(f"wrote {OUT.relative_to(ROOT)} — {len(boards)} boards, {len(keys)} answer keys, "
          f"{n_ref} reference wirings, {rows} frequency rows, "
          f"{ncand} candidate pin maps, {power_count} power enables")
    return 0


if __name__ == "__main__":
    if {"-h", "--help"} & set(sys.argv[1:]):
        print(__doc__.strip() + "\n\nusage: boardgen.py [--check]   --check: exit 1 when a generated header is stale")
        sys.exit(0)
    sys.exit(main())
