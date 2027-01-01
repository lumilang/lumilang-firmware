#!/usr/bin/env python3
"""
experimental_boards — the experimental board files, generated in memory from the reference catalogue (CI-42).

@req HW-74

    tools/experimental_boards.py report [--list] # counts, with --list every entry left out with its reason, then the display facts by source
    tools/experimental_boards.py lines           # "<chip>\\t<setup line>" per board (panel/test/test_setup_door.c)
    tools/experimental_boards.py show ID         # the board file generated for one id
    tools/experimental_boards.py catalogue PATH  # the importable boards.json artifact

A catalogue entry (boards/reference/esp32-display-pinmaps.yaml) becomes an
experimental board (a board file, held in memory and never committed, CI-42) only when the panel image can drive its controller on
its bus and the entry states a whole, consistent pin map: SPI, i80, QSPI, RGB and
MIPI-DSI buses (an RGB or DSI panel also its timing, and a DSI panel its link). The same physical
board listed by several sources is one file, from the best source (esp-bsp
and vendors, LovyanGFX, Arduino_GFX, TFT_eSPI, the rest), naming the others and
where their pins differ. Hand-written boards/<id>.yml are never touched, and a
catalogue entry equal to one is left out. `catalogue()` is the same set as one versioned
record an API can import. Output is a pure function of the inputs: the same catalogue gives the same bytes, so a
better-ranked listing of a board takes its id unless the page already offered the board (PUBLISHED_IDS).
"""
import argparse
import difflib
import hashlib
import json
import re
import sys
from pathlib import Path

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
import boardgen  # noqa: E402
import derived_cache  # noqa: E402
import driver_table  # noqa: E402

# libyaml where the wheel has it: the pure-Python parser takes about 3 s over the catalogue, every call.
LOADER = getattr(yaml, "CSafeLoader", yaml.SafeLoader)

ROOT = Path(__file__).resolve().parent.parent
ID_MAX = 31   # panel_config_t.id is char[32]
PUBLISHED_IDS = "boards/reference/published-ids.txt"   # one id per line, only ever added to: an id the page offered keeps its board

SCANNED_BUSES = ("rgb", "mipi_dsi")   # buses whose panel scans by timing, so the setup line needs it


def chip_key(chip):
    """The key panel/main/setup_pins.h tables a chip under: ESP32-S3 is S3, ESP32 is ESP32."""
    return chip if chip == "ESP32" else str(chip).removeprefix("ESP32-")
BUSES = ("spi", "i80", "qspi", "rgb", "mipi_dsi")
ROLES = {"spi": ("sck", "mosi", "cs", "dc", "rst", "backlight"),
         "i80": ("wr", "rd", "dc", "cs", "rst", "backlight"),
         "qspi": ("sck", "d0", "d1", "d2", "d3", "cs", "rst", "backlight"),
         "rgb": ("de", "vsync", "hsync", "pclk", "backlight"),
         "mipi_dsi": ("rst", "backlight")}
MUST_BE_PIN = {"spi": ("sck", "mosi", "dc"), "i80": ("wr", "dc"), "qspi": ("sck", "d0", "d1", "d2", "d3", "cs"),
               "rgb": ("de", "vsync", "hsync", "pclk"), "mipi_dsi": ()}
SOURCE_KEY = {"d0": "io0", "d1": "io1", "d2": "io2", "d3": "io3"}   # the catalogue's names for QSPI data lines
# An AMOLED has no backlight pin; a reset may sit behind an expander, or an SPI controller take its reset by command.
UNSTATED_OK = {"spi": ("rst",), "qspi": ("rst", "backlight"), "mipi_dsi": ("rst",)}
RGB_ORDER = "R0-R4,G0-G5,B0-B4"
INIT_BUS = ("ST7701",)   # RGB controllers that scan only after a 3-wire SPI init
TIMING = ("pclk_hz", "hsync_pulse_width", "hsync_back_porch", "hsync_front_porch", "vsync_pulse_width", "vsync_back_porch",
          "vsync_front_porch")
RGB_FLAGS = ("hsync_idle_low", "vsync_idle_low", "pclk_active_neg")
SDIO_LINES = ("clk", "cmd", "d0", "d1", "d2", "d3", "reset")
# The catalogue's display and touch roles on an expander, as io_expander names them; another such role has no setup-line field.
EXPANDER_ROLES = {"backlight": "backlight", "lcd_rst": "lcd_reset", "touch_rst": "touch_reset", "lcd_init_cs": "lcd_init_cs",
                  "lcd_init_sck": "lcd_init_sck", "lcd_init_mosi": "lcd_init_sda", "lcd_power": "lcd_power", "lcd_en": "lcd_power",
                  "lcd_enable_power": "lcd_power", "lcd_vdd_en": "lcd_power", "disp_en": "lcd_power", "bl_en": "backlight"}
# @req HW-161 @req DEV-70: a supply, or a co-processor's reset, held from start, so an exhold= entry and no eighth expio= role
HELD_ROLES = {"touch_en": 1, "touch_enable": 1, "coprocessor_rst": 1}
IGNORED_ROLES = ("touch_int",)   # no field: the touch part is polled, a GT911 tried on both addresses; its line stays an input
SCREEN_ROLE = re.compile(r"^(?:lcd|disp|bl_|backlight|touch)")
EXPANDER_STANDS_FOR = {"backlight": "backlight", "rst": "lcd_reset", "cs": "lcd_cs"}   # a display pin role an expander line may carry instead
HELD_SUPPLIES = ("display", "touch", "board")   # power enables a generated file holds from boot (HW-83)
# Glass that is a window into a larger controller RAM, at an offset that differs by board (HW-74).
WINDOWED = ("ST7735", "GC9107")
VENDOR_RANK = ((r"espressif/esp-bsp", 0), (r"lovyan03/LovyanGFX", 1),
               (r"moononournation/Arduino_GFX", 2), (r"Bodmer/TFT_eSPI", 3))
ORIENTATION_FLAGS = ("swap_xy", "mirror_x", "mirror_y")   # by hand in the corpus: the controller's MADCTL flips this project's driver needs for an upright picture
FACT_KEYS = ("diagonal_inch", "diagonal_inch_source", "diagonal_marketed", "diagonal_marketed_source", "shape", "shape_source", "tech", "tech_source")   # @req HW-109
ACRONYMS = {"esp", "tft", "lcd", "led", "usb", "otg", "cyd", "hmi", "eye", "box", "ttgo", "bsp"}
PSRAM_MODULE = re.compile(r"WROVER|D0WDR2|D2WD|PICO[-_ ]?(?:D4|V3)", re.I)   # modules that wire GPIO 16/17 to PSRAM or flash
LIBRARY_SETUP_PREFIX = re.compile(r"^tft_espi_setup\d+[a-z]?_")
HEADER = ["# GENERATED by tools/experimental_boards.py from boards/reference/esp32-display-pinmaps.yaml; do not edit.",
          "# Experimental: pins are the sources' words, not yet confirmed on a real screen. To promote, save this text as",
          "# boards/<id>.yml (`experimental_boards.py show <id>`), drop `experimental`, and keep `source:` (the upstream licences require the attribution).",
          "# @req HW-74", ""]


def reserved_pins(root=ROOT):
    """{chip key: [max, gap low/high, flash bus low/high, PSRAM bus low/high]} read from panel/main/setup_pins.h."""
    text = (root / "panel" / "main" / "setup_pins.h").read_text()
    return {key: [int(number) for number in body.split(",")[:7]]
            for key, body in re.findall(r"\[SETUP_CHIP_(\w+)\]\s*=\s*\{([^}]*)\}", text)}


def reserved_reason(table, chip_key, gpio, psram_pins_taken=True):
    """Why `gpio` is not the panel's on this chip (the door's refusal, PSRAM in use unless `psram_pins_taken` is false), or None."""
    top, gap_low, gap_high, bus_low, bus_high, psram_low, psram_high = table[chip_key]
    if gpio > top or gap_low <= gpio <= gap_high:
        return "not a GPIO on this chip"
    if bus_low <= gpio <= bus_high:
        return "the chip's flash bus"
    return "the PSRAM or in-package flash bus" if psram_pins_taken and psram_low <= gpio <= psram_high else None


def sources_of(entry):
    found = entry.get("source")
    return [str(url) for url in (found if isinstance(found, list) else [found]) if url]


def source_rank(entry):
    """Lower is better: esp-bsp and the board's own vendor, LovyanGFX, Arduino_GFX, TFT_eSPI, the rest."""
    vendor = re.sub(r"\W+", "", str(entry.get("vendor", ""))).lower()
    best = 5
    for url in sources_of(entry):
        rank = next((rank for pattern, rank in VENDOR_RANK if re.search(pattern, url)), 5)
        owner = re.search(r"github\.com/([^/]+)/", url)
        if vendor and vendor != "generic" and owner and vendor in re.sub(r"\W+", "", owner.group(1)).lower():
            rank = 0
        best = min(best, rank)
    return best


def plain(text):
    """A string the small page reader and PyYAML both read unquoted."""
    text = re.sub(r"\s+", " ", str(text).replace('"', "").replace("'", "")).strip()
    text = text.replace(": ", " - ").replace(" #", " ")
    return text.lstrip("-?:,[]{}&*!|>%@`") or "unnamed"


def panel_id(ident, taken):
    """The id the panel stores (31 characters at most): cut at a word, a hash added if another id has it."""
    if len(ident) <= ID_MAX:
        return ident
    whole = LIBRARY_SETUP_PREFIX.sub("", ident)
    cut = whole[:ID_MAX]
    cut = cut[:cut.rfind("_")] if "_" in cut else cut
    if len(whole) <= ID_MAX and re.fullmatch(r"esp32([a-z]\d)?", cut):   # a chip's name is no board's id; published cuts stay
        cut = whole
    return cut if cut not in taken else cut[:ID_MAX - 5] + "_" + hashlib.sha1(ident.encode()).hexdigest()[:4]


def title_of(entry_name, vendor, ident):
    """A readable board name: the source's, else the id's words; the maker in front when the name lacks it."""
    text = str(entry_name or "")
    if "_" in text and " " not in text:
        text = LIBRARY_SETUP_PREFIX.sub("", text)
    if text and "_" not in text:
        base = plain(text)
    else:
        words = LIBRARY_SETUP_PREFIX.sub("", text or ident).split("_")
        base = " ".join(word.upper() if re.search(r"\d", word) or word in ACRONYMS else word.capitalize() for word in words if word)
    maker = re.sub(r"\s*\(.*", "", vendor).strip()
    return base if maker.lower() in ("generic", "unbranded", "unnamed", "") or maker.lower() in base.lower() else f"{maker} {base}"


def int_pin(value):
    return value if isinstance(value, int) and not isinstance(value, bool) else None


def whole_pin(value):
    """A stated GPIO (0 or more), else None."""
    pin = int_pin(value)
    return pin if pin is not None and pin >= 0 else None


def spi_touch(touch, panel_pins, family):
    """(dict, None) for an SPI touch controller on the panel's bus or, with sck and mosi, on its own (HW-40), else (None, why)."""
    if whole_pin(touch.get("cs")) is None:
        return None, "touch chip select is not stated"
    miso = int_pin(touch.get("miso"))
    out = {"controller": family, "bus": "spi", "cs": touch["cs"], "miso": panel_pins.get("miso", -1) if miso is None else miso}
    if touch.get("separate_spi_bus") or any(int_pin(touch.get(role)) not in (None, panel_pins.get(role)) for role in ("sck", "mosi")):
        if any(whole_pin(touch.get(role)) is None for role in ("sck", "mosi", "miso")):
            return None, "touch is on its own SPI bus, whose pins are not all stated"
        out.update(sck=touch["sck"], mosi=touch["mosi"])
    if int_pin(touch.get("irq")) is not None:
        out["irq"] = touch["irq"]
    return out, None


def i2c_touch(touch, known):
    """(dict, None) for an I2C touch controller with both lines stated, else (None, why)."""
    if whole_pin(touch.get("sda")) is None or whole_pin(touch.get("scl")) is None:
        return None, "touch I2C pins are not stated"
    out = {"controller": known, "bus": "i2c", "sda": touch["sda"], "scl": touch["scl"]}
    out.update({role: touch[role] for role in ("rst", "int") if whole_pin(touch.get(role)) is not None})
    return out, None


def touch_of(entry, panel_pins, classifier):
    """(touch dict for the board file, why not) from the catalogue's touch block; `classifier` names the touch families board_io drives."""
    touch = entry.get("touch")
    if not isinstance(touch, dict) or not touch.get("controller"):
        return None, None
    name = str(touch["controller"])
    known, on_spi = classifier.touch_family(name)
    if not known or re.search(r"\bor\b|/|auto|selectable", name, re.I):
        return None, f"touch controller {name!r} is not one the panel image names"
    if on_spi:
        return spi_touch(touch, panel_pins, known)
    return i2c_touch(touch, known)


def wiring_problem(entry, classifier):
    """Why the stated wiring is not safe to drive, or None (HW-74): the sources disagree on a display pin or on the touch chip
    select, or an I2C touch part is put on SPI, whose lines would be driven as a chip select and a bus it is not on."""
    disputed = set(entry.get("conflict_on") or []) if entry.get("conflict") else set()
    if {"pins." + role for role in ROLES[entry["panel"]["bus"]]} & disputed:
        return "the sources disagree on a display pin"
    if "touch.cs" in disputed:
        return "the sources disagree on the touch chip select, a line the panel drives"
    touch = entry.get("touch")
    if not isinstance(touch, dict) or touch.get("bus") != "spi" or not touch.get("controller"):
        return None
    known, on_spi = classifier.touch_family(str(touch["controller"]))
    return f"the source puts the {touch['controller']} touch chip, an I2C part, on SPI" if known and not on_spi else None


def controller_problem(entry, support):
    """Why the panel image cannot drive this entry's controller on its bus and chip, or None: the support result's driver nodes."""
    panel = entry.get("panel") or {}
    bus, controller = panel.get("bus"), panel.get("controller")
    if not isinstance(controller, str) or not controller.strip():
        return "the source names no single display controller"
    if bus not in BUSES:
        return f"{bus or 'no'} bus: the setup line describes SPI, i80, QSPI, RGB and MIPI-DSI panels only"
    why = support.result_of_entry(entry)["driver_why"]
    if why:
        return why
    if not int_pin(panel.get("width")) or not int_pin(panel.get("height")) or panel["width"] <= 0 or panel["height"] <= 0:
        return "the source does not state the screen size"
    return None


def stated_pins(bus, pins):
    """({role: gpio}, None) with -1 for a role the bus may leave unstated, else (None, why)."""
    shown = {}
    for role in ROLES[bus]:
        key = SOURCE_KEY.get(role, role)
        if int_pin(pins.get(key)) is None and role not in UNSTATED_OK.get(bus, ()):
            return None, f"the source states no {key} pin"
        shown[role] = -1 if int_pin(pins.get(key)) is None else pins[key]
    if any(shown[role] < 0 for role in MUST_BE_PIN[bus]):
        return None, "a signal the bus needs is marked unused"
    return shown, None


def window_problem(entry):
    """Why glass that is a window into a larger controller RAM cannot be placed, or None."""
    panel = entry["panel"]
    if str(panel["controller"]).upper().startswith(WINDOWED) and window_of(panel) is None:
        return f"the source does not state where the {panel['controller']} glass sits in the controller's RAM"
    return None


def window_of(panel):
    """The glass's [x, y] offset in controller RAM when the catalogue states one, else None."""
    offset = panel.get("offset")
    whole = isinstance(offset, list) and len(offset) == 2 and all(type(number) is int and number >= 0 for number in offset)
    return offset if whole else None


def display_pins(entry, expander=None):
    """(({role: gpio}, data lines or None), None) when the entry states every pin its bus needs (a role an expander
    carries is none as a GPIO), else (None, why)."""
    bus, pins = entry["panel"]["bus"], dict(entry.get("pins") or {})
    carrying = set((expander or {}).get("pins", {})) | {hold["role"] for hold in (expander or {}).get("holds", [])}
    for role, carried in EXPANDER_STANDS_FOR.items():
        if int_pin(pins.get(role)) is None and carried in carrying:
            pins[role] = -1
    if int_pin(pins.get("backlight")) is None and entry["panel"].get("tech") == "epaper":
        pins["backlight"] = -1   # an e-paper panel has none, as the support manifest says
    shown, why = stated_pins(bus, pins)
    if why:
        return None, why
    return {"spi": spi_data, "qspi": qspi_data, "rgb": rgb_data, "mipi_dsi": lambda entry, shown, data: ((shown, None), None)}.get(
        bus, parallel_data)(entry, shown, pins.get("data"))


def spi_data(entry, shown, data):
    pins = entry.get("pins") or {}
    shown["miso"] = -1 if int_pin(pins.get("miso")) is None else pins["miso"]
    busy = int_pin(pins.get("busy"))
    if busy is not None and busy >= 0:
        shown["busy"] = busy   # an e-paper's: without it the page leaves the board out (boardsite.busy_missing)
    return ((shown, None), None) if data is None else (None, "an SPI entry carrying a data bus is ambiguous")


def qspi_data(entry, shown, data):
    same = data is None or data == [shown[role] for role in ("d0", "d1", "d2", "d3")]
    return ((shown, None), None) if same else (None, "a QSPI entry whose data lines differ from io0-io3")


def whole_bus(data, widths):
    return isinstance(data, list) and len(data) in widths and all(whole_pin(line) is not None for line in data)


def parallel_data(entry, shown, data):
    return ((shown, data), None) if whole_bus(data, (8, 16)) else (None, "the source lacks a whole 8 or 16 line data bus")


def rgb_data(entry, shown, data):
    """The 16 RGB lines in esp_lcd's D0-D15 order, B0-B4, G0-G5, R0-R4, from the catalogue's R, G, B."""
    if whole_bus(data, (16,)) and entry.get("data_order") == RGB_ORDER:
        return (shown, data[11:] + data[5:11] + data[:5]), None
    return None, f"the source lacks 16 RGB data lines labelled {RGB_ORDER}"


def scan_of(entry, expander=None):
    """({timing, init, and init_spi or dsi}, None) when an RGB or DSI entry states what its panel scans by; ({}, None)
    for another bus; else (None, why)."""
    bus, timing = entry["panel"]["bus"], entry.get("timing") or {}
    if bus not in SCANNED_BUSES:
        return {}, None
    least = {"pclk_hz": 1}   # a porch or pulse may be 0; a pixel clock may not
    missing = next((key for key in TIMING if type(timing.get(key)) is not int or timing[key] < least.get(key, 0)), None)
    if missing:
        return None, f"the source states no {missing}"
    extra, why = dsi_link(entry, timing) if bus == "mipi_dsi" else rgb_scan(entry, timing, expander)
    return (None, why) if why else ({"timing": timing, "init": entry["panel"].get("init")} | extra, None)


def dsi_link(entry, timing):
    link = entry.get("mipi_dsi") or {}
    stated = [link.get("data_lanes"), link.get("lane_bitrate_mbps"), *((link.get("phy_ldo") or {}).get(key) for key in ("channel", "mv"))]
    return ({"dsi": link}, None) if all(type(value) is int and value > 0 for value in stated) else (
        None, "the source states no DSI lanes, lane rate or PHY LDO")


def init_on_gpio(entry):
    """@req HW-201: whether an RGB entry's init clock and data are GPIOs and its chip select is not, so an expander `lcd_cs`
    is that bus's chip select."""
    spi = (entry.get("pins") or {}).get("init_spi")
    return entry["panel"]["bus"] == "rgb" and isinstance(spi, dict) and whole_pin(spi.get("cs")) is None and all(
        whole_pin(spi.get(line)) is not None for line in ("sck", "mosi"))


def image_of(entry):
    """The published image an entry's chip, flash and PSRAM take."""
    return image_class_of({"chip": entry["mcu"], "flash_mb": flash_of(entry)[0], "psram_mode": psram_mode_of(entry)})


def class_sets(entry, setting):
    """Whether the image class an entry's chip, flash and PSRAM take sets `setting` in its panel fragments."""
    image = image_of(entry)
    fragments = [ROOT / "panel" / name for name in (f"sdkconfig.defaults.{image}", f"sdkconfig.{image}")]
    return any(setting in fragment.read_text().splitlines() for fragment in fragments if fragment.is_file())


def rgb_scan(entry, timing, expander=None):
    """An RGB panel's sync levels and, for a controller that needs one, its 3-wire init bus: native GPIOs, all three
    lines on the expander, or the chip select there and the rest on GPIOs in a class that drives the mix (HW-201)."""
    unstated = next((flag for flag in RGB_FLAGS if not isinstance(timing.get(flag), bool)), None)
    if unstated:
        return None, f"the source states no {unstated}"
    if timing.get("de_idle_high") or timing.get("pclk_idle_high"):
        return None, "a DE or pclk that idles high, which the setup line cannot say"
    controller = str(entry["panel"]["controller"])
    if not controller.upper().startswith(INIT_BUS):
        return {"init_spi": None}, None
    spi = (entry.get("pins") or {}).get("init_spi")
    init = [spi.get(role) for role in ("cs", "sck", "mosi")] if isinstance(spi, dict) else []
    if len(init) == 3 and all(whole_pin(pin) is not None for pin in init):
        return {"init_spi": init}, None
    if {"lcd_init_cs", "lcd_init_sck", "lcd_init_sda"} <= set((expander or {}).get("pins", {})):
        return {"init_spi": None}, None
    return mixed_init(entry, controller, expander)


def mixed_init(entry, controller, expander):
    """@req HW-201: ({init_spi: [-1, sck, mosi]}, None) for a chip select on the expander beside GPIO clock and data, in a
    class that drives the mix; else (None, why)."""
    if not (init_on_gpio(entry) and "lcd_init_cs" in (expander or {}).get("pins", {})):
        return None, f"the {controller} scans only after its 3-wire init, and the source states no init bus on GPIOs"
    if not class_sets(entry, "CONFIG_BOARD_IO_ST7701_MIXED_BUS=y"):
        return None, f"the {controller}'s init bus mixes expander and GPIO lines, which its image class does not drive"
    spi = entry["pins"]["init_spi"]
    return {"init_spi": [-1, spi["sck"], spi["mosi"]]}, None


def expander_of(entry, classifier):
    """(io_expander record, None) when an entry's display or touch lines sit on one expander the panel drives,
    (None, None) when none do, else (None, why)."""
    held = screen_expanders(entry)
    if not held:
        return None, None
    expander, roles = held[0]
    chip, address = str(expander.get("chip") or "unnamed"), expander.get("addr")
    bus, gpio_init = entry["panel"]["bus"], init_on_gpio(entry)
    why = expander_refusal(held, chip, address, classifier, bus, gpio_init)
    pair, why = (None, why) if why else expander_pair(entry, expander, chip)
    pins, low, holds, why = (None, None, None, why) if why else expander_pins(roles, chip, bus, None if chip == "CH422G" else address, gpio_init)
    if why:   # a published SPI, i80 or QSPI file keeps its id without the expander; the support table lists it unsupported
        return None, why if entry["panel"]["bus"] in SCANNED_BUSES else None
    return {"chip": chip, "address": address if chip != "CH422G" else None, "sda": pair[0], "scl": pair[1], "pins": pins, "low": low, "holds": holds}, None


def screen_expanders(entry):
    """[(expander, {role: its line})] of each expander holding an entry's display or touch lines."""
    held = [(expander, {role: value for role, value in (expander.get("roles") or {}).items() if SCREEN_ROLE.match(str(role)) or role in HELD_ROLES})
            for expander in entry.get("expanders") or []]
    return [(expander, roles) for expander, roles in held if any(SCREEN_ROLE.match(str(role)) for role in roles)]


def role_plan(bus, roles, gpio_init=False):
    """({catalogue role: io_expander role}, {catalogue role: level held}, [roles with no field]) of an expander's screen roles.
    An `lcd_cs` is the init bus's chip select beside its clock and data, here or on GPIOs (`gpio_init`), else an SPI
    panel's chip select, held low."""
    init_bus = {"lcd_init_sck", "lcd_init_mosi"} <= set(roles) or gpio_init
    mapped, holds, unmapped = {}, {}, []
    for role in sorted(roles):
        if role in EXPANDER_ROLES:
            mapped[role] = EXPANDER_ROLES[role]
        elif role == "lcd_cs" and init_bus:
            mapped[role] = "lcd_init_cs"
        elif role == "lcd_cs" and bus == "spi":
            holds[role] = 0
        elif role in HELD_ROLES:
            holds[role] = HELD_ROLES[role]
        elif role not in IGNORED_ROLES:
            unmapped.append(role)
    return mapped, holds, unmapped


def expander_refusal(held, chip, address, classifier, bus, gpio_init=False):
    """Why the first expander holding screen lines cannot be the file's io_expander, or None."""
    roles = held[0][1]
    unmapped = role_plan(bus, roles, gpio_init)[2]
    if len(held) > 1 or not classifier.expander_driven(chip) or unmapped:
        return f"the {(unmapped or sorted(roles))[0]} is on a {chip} expander, which a generated file does not drive"
    if chip != "CH422G" and not (isinstance(address, str) and re.fullmatch(r"0x[0-9a-f]{2}", address)):
        return f"the {chip} expander's address is not stated"
    return None


def expander_pair(entry, expander, chip):
    """((sda, scl), None) of the one I2C bus the expander names (any, when it names none and there is one), else (None, why)."""
    named = expander.get("bus")
    buses = [bus for bus in entry.get("i2c") or [] if not named or named in [bus.get("name"), *(bus.get("also_named") or [])]]
    if len(buses) != 1 or whole_pin(buses[0].get("sda")) is None or whole_pin(buses[0].get("scl")) is None:
        return None, f"the {chip} expander's I2C pins are not stated"
    return (buses[0]["sda"], buses[0]["scl"]), None


def stated_level(value, default):
    """1 or 0 as the entry's `active`/`init_level` says high or low, else the default."""
    return {"high": 1, "low": 0}.get((value.get("active") or value.get("init_level")) if isinstance(value, dict) else None, default)


def pin_of_role(value):
    """The one pin a catalogue role names, or None."""
    return value.get("pin") if isinstance(value, dict) else None


def expander_pins(roles, chip, bus, address, gpio_init=False):
    """({io_expander role: pin}, [roles active low], [{role, pin, level} to hold], None), else (None, None, None, why) for a role
    without one pin or holds that cannot be written at `address`."""
    mapped, held, _ = role_plan(bus, roles, gpio_init)
    if held and (address is None or not 0x08 <= int(address, 16) <= 0x77):
        return None, None, None, f"the {sorted(held)[0]} on the {chip} expander needs a 7-bit address for its hold"
    pins, low = {}, []
    for role in sorted(mapped):
        name, pin = mapped[role], pin_of_role(roles[role])
        if whole_pin(pin) is None or name in pins:
            return None, None, None, f"the {role} on the {chip} expander has no single pin"
        pins[name] = pin
        low += [name] if name in ("backlight", "lcd_power") and stated_level(roles[role], 1) == 0 else []
    holds, why = hold_entries(roles, held, pins, low, chip)
    why = why or interrupt_clash(roles, pins, holds or [], chip)
    return (None, None, None, why) if why else (pins, low, holds, None)


def interrupt_clash(roles, pins, holds, chip):
    """@req HW-67. Why a driven or held role sits on the touch_int line, which must stay an input the touch part drives; else None."""
    line = pin_of_role(roles.get("touch_int"))
    drivers = [name for name, pin in pins.items() if pin == line] + [hold["role"] for hold in holds if hold["pin"] == line]
    return f"the {drivers[0]} on the {chip} expander drives the touch_int line" if line is not None and drivers else None


def hold_entries(roles, held, pins, low, chip):
    """([{role, pin, level}], None), else (None, why): a hold on a pin that `backlight` or `lcd_power` drives at that level is that role."""
    holds = {}
    for role in sorted(held):
        pin, level = pin_of_role(roles[role]), stated_level(roles[role], held[role])
        if whole_pin(pin) is None or pin > 15:
            return None, f"the {role} on the {chip} expander has no single pin"
        driver = next((name for name, driven in pins.items() if driven == pin), None)
        if driver and not (driver in ("backlight", "lcd_power") and (driver in low) == (level == 0)):
            return None, f"the {role} on the {chip} expander shares a pin with the {driver} at another level"
        if not driver and holds.setdefault(pin, {"role": role, "pin": pin, "level": level})["level"] != level:
            return None, f"the {role} on the {chip} expander is held at two levels"
    return list(holds.values()), None


def supplies_of(entry):
    """[(gpio, level)] of the display, touch and board supplies whose GPIO and level the source states."""
    out = []
    for supply in entry.get("power_enable") or []:
        powers = set(str(supply.get("powers") or "").split(","))
        if powers & set(HELD_SUPPLIES) and whole_pin(supply.get("pin")) in range(49) and supply.get("level") in ("high", "low") \
                and "expander" not in supply and supply["pin"] not in [gpio for gpio, _ in out]:
            out.append((supply["pin"], supply["level"]))
    return out[:4]


def led_of(entry, taken, chip, table, psram_pins_taken):
    """[r, g, b, level] of the entry's discrete RGB LED when its three GPIOs and active level are stated, no other role has a
    pin of it and the chip can drive them; else None, and the board is still offered. @req HW-172"""
    for led in entry.get("leds") or []:
        pins = [whole_pin(led.get(colour)) for colour in "rgb"]
        if led.get("kind") == "rgb" and None not in pins and max(pins) <= 48 and len(set(pins)) == 3 and led.get("active") in ("low", "high") \
                and not set(pins) & taken and not pin_use_problem([("led", pin) for pin in pins], chip, table, psram_pins_taken):
            return {"pins": pins, "active": led["active"]}
    return None


def led_beside(entry, used, extra, table):
    """led_of() for the pins the display, touch, supplies, init lines and coprocessor already hold. @req HW-172"""
    taken = {pin for _, pin in used} | {gpio for gpio, _ in extra["supplies"]} | {pin for pin in extra["scan"].get("init_spi") or [] if pin >= 0}
    taken |= {pin for pin in ((extra["coprocessor"] or {}).get("pins") or {}).values()}
    return led_of(entry, taken, chip_key(entry["mcu"]), table, takes_psram_pins(entry))


def light_of(entry, taken, chip, table, psram_pins_taken):
    """The entry's light sensor on an ADC pin as {adc, kind, ohms, power} when its kind and the resistor that kind needs are stated
    (DEV-69), its supply from a `power_enable` that powers `light`; None when absent, unstated or on a pin another role holds."""
    sensor = next((item for item in entry.get("sensors") or [] if isinstance(item, dict) and item.get("name") == "light"), None) or {}
    needed = {"phototransistor": "load_ohms", "photoresistor": "pull_up_ohms"}.get(sensor.get("kind"))
    pin = whole_pin(sensor.get("pin"))
    if not needed or pin is None or pin > 48 or type(sensor.get(needed)) is not int or pin in taken:
        return None
    supply = light_supply(entry)
    used = [("light", pin)] + ([("light power", supply["pin"])] if supply else [])
    if pin_use_problem(used, chip, table, psram_pins_taken):
        return None
    return {"adc": pin, "kind": sensor["kind"], "load_ohms": sensor.get("load_ohms"), "pull_up_ohms": sensor.get("pull_up_ohms"),
            "power": {"gpio": supply["pin"], "level": supply["level"]} if supply else None}


def light_supply(entry):
    """The `power_enable` on a chip GPIO, with a level, that powers `light`, or None. @req DEV-69"""
    return next((item for item in entry.get("power_enable") or [] if "light" in str(item.get("powers") or "").split(",")
                 and whole_pin(item.get("pin")) in range(49) and item.get("level") in ("high", "low") and "expander" not in item), None)


def light_beside(entry, used, extra, table):
    """light_of() beside the pins the display, touch, supplies, init lines, coprocessor, LED and relays hold. @req DEV-69"""
    taken = {pin for _, pin in used} | set(extra["scan"].get("init_spi") or []) | set((extra["led"] or {}).get("pins") or [])
    taken |= {pin for pin in ((extra["coprocessor"] or {}).get("pins") or {}).values()} | {relay["gpio"] for relay in extra["relays"]}
    taken |= {gpio for gpio, _ in extra["supplies"] if not any(item.get("pin") == gpio and "light" in str(item.get("powers") or "").split(",")
                                                                for item in entry.get("power_enable") or [])}
    return light_of(entry, taken, chip_key(entry["mcu"]), table, takes_psram_pins(entry))


def knob_beside(entry, used, extra, table):
    """The entry's rotary encoder as {a, b, edges, press} from its `buttons` ENCODER_A, ENCODER_B and, where stated, an active low
    ENCODER_PRESS; `edges_per_click` stands on ENCODER_A, 4 when no source says. None when a contact is unstated, or on a pin
    another role holds. @req HW-42"""
    stated = {item.get("name"): item for item in entry.get("buttons") or [] if isinstance(item, dict)}
    contacts = {name: whole_pin((stated.get(f"ENCODER_{name}") or {}).get("pin")) for name in ("A", "B", "PRESS")}
    if (stated.get("ENCODER_PRESS") or {}).get("active") != "low":
        contacts["PRESS"] = None
    taken = {pin for _, pin in used} | set(extra["scan"].get("init_spi") or []) | {gpio for gpio, _ in extra["supplies"]}
    taken |= {pin for pin in ((extra["coprocessor"] or {}).get("pins") or {}).values()}
    pins = [(f"encoder {name.lower()}", pin) for name, pin in contacts.items() if pin is not None]
    edges = (stated.get("ENCODER_A") or {}).get("edges_per_click", 4)
    if None in (contacts["A"], contacts["B"]) or edges not in boardgen.KNOB_EDGES or any(pin > 48 or pin in taken for _, pin in pins) \
            or pin_use_problem(pins, chip_key(entry["mcu"]), table, takes_psram_pins(entry)):
        return None
    return {"a": contacts["A"], "b": contacts["B"], "edges": edges, "press": contacts["PRESS"]}


def relay_of(part, taken, chip, table, psram_pins_taken):
    """The part as a relay {gpio, active} when it is named relayN, states a GPIO 0-48 and a level, and nothing else holds the pin."""
    pin = whole_pin(part.get("pin"))
    if re.fullmatch(r"relay\d+", str(part.get("name"))) and pin is not None and pin <= 48 and part.get("active") in ("low", "high") \
            and pin not in taken and not pin_use_problem([("relay", pin)], chip, table, psram_pins_taken):
        return {"gpio": pin, "active": part["active"]}
    return None


def relays_beside(entry, used, extra, table):
    """The relays (`other` entries) relay_of() takes, at most four, beside the pins the other roles hold. @req HW-172"""
    taken = {pin for _, pin in used} | {gpio for gpio, _ in extra["supplies"]} | {pin for pin in extra["scan"].get("init_spi") or [] if pin >= 0}
    taken |= {pin for pin in ((extra["coprocessor"] or {}).get("pins") or {}).values()} | set((extra["led"] or {}).get("pins") or [])
    found = []
    for part in entry.get("other") or []:
        relay = relay_of(part, taken, chip_key(entry["mcu"]), table, takes_psram_pins(entry))
        if relay:
            found.append(relay)
            taken.add(relay["gpio"])
    return found[:4]


# @req DEV-43: the catalogue's clock chips the panel reads, by the part= name it knows them by.
CLOCK_DRIVERS = {"PCF85063A": "pcf85063", "PCF85063": "pcf85063", "PCF8563": "pcf8563", "BM8563": "pcf8563"}


def clock_address(clock):
    """The clock's one address, also when the catalogue gives a datasheet's one address as a list; None for none or several."""
    address = clock.get("addr")
    address = address[0] if isinstance(address, list) and len(address) == 1 else address
    return address.lower() if isinstance(address, str) else None


def on_touch_pair(entry, touch, chip):
    """Whether `chip` sits on the touch pair: the bus on that pair lists it, or the entry states that one I2C bus alone."""
    buses = [bus for bus in entry.get("i2c") or [] if isinstance(bus, dict)]
    on_pair = [bus for bus in buses if (bus.get("sda"), bus.get("scl")) == (touch["sda"], touch["scl"])]
    devices = [device for bus in on_pair for device in bus.get("devices") or [] if isinstance(device, dict)]
    return any(str(device.get("chip")).upper() == chip for device in devices) or (len(on_pair) == 1 and len(buses) == 1)


def clock_of(entry, touch):
    """@req DEV-43: the entry's clock chip as a part on the touch pair; None for a chip the panel does not read or one on
    another bus."""
    clock = entry.get("rtc") if isinstance(entry.get("rtc"), dict) else {}
    chip = str(clock.get("chip")).upper()
    driver, address = CLOCK_DRIVERS.get(chip), clock_address(clock)
    if not driver or not address or not touch or touch.get("bus") != "i2c" or not on_touch_pair(entry, touch, chip):
        return None
    return {"driver": driver, "addr": address}


# @req HW-285: the boards whose display depends on an AXP2101 rail board_io sets, by the part= name of `pmic.display_rails`, with
# the I2C pair (sda, scl) its maker wires the chip to. A record names one; `none` says its display needs no rail.
PMIC_RAILS = {"cores3bl": (12, 11), "ws206pwr": (15, 14)}


def rail_image_problem(entry):
    """Why the image this entry's board takes does not carry the power chip rails, or None: only some do (targets.json
    `experimental_fragments`). @req HW-285"""
    image = image_of(entry)
    carrying = driver_table.switches_of_some_images().get("BOARD_IO_PMIC_PANEL", set())
    return None if image in carrying else f"the display needs a power chip rail, which the {image} image does not carry"


def rails_of(entry, touch):
    """(the entry's rail part or None, why it cannot be reached or None): the chip is opened on the touch pair, which must be its
    maker's, by an image that carries the driver. @req HW-285"""
    pmic = entry.get("pmic") if isinstance(entry.get("pmic"), dict) else {}
    driver = pmic.get("display_rails")
    if driver in (None, "none"):
        return None, None
    if driver not in PMIC_RAILS:
        return None, f"the display needs the power chip rail {driver}, which the firmware does not set"
    if not touch or touch.get("bus") != "i2c" or (touch.get("sda"), touch.get("scl")) != PMIC_RAILS[driver]:
        return None, f"the power chip of {driver} sits on sda {PMIC_RAILS[driver][0]} scl {PMIC_RAILS[driver][1]}, not on this touch pair"
    why = rail_image_problem(entry)
    return (None, why) if why else ({"driver": driver, "addr": "0x34"}, None)


def coprocessor_of(entry):
    """{line: gpio} and the chip of a P4 entry whose coprocessor's seven SDIO lines are all stated, or of any entry whose
    co-processor speaks the panel's COBS UART protocol on two stated GPIOs (DEV-70), else None."""
    stated = entry.get("coprocessor") or {}
    if stated.get("transport") == "uart":
        pins = boardgen.coprocessor_link_of(stated)
        return {"chip": plain(stated.get("chip") or "unnamed"), "transport": "uart", "pins": dict(zip(("tx", "rx"), pins))} if pins else None
    pins = {line: stated.get(line) for line in SDIO_LINES}
    if entry.get("mcu") != "ESP32-P4" or not all(whole_pin(pin) is not None for pin in pins.values()):
        return None
    return {"chip": plain(stated.get("chip") or "unnamed"), "pins": pins}


def pin_use_problem(used, chip_key, table, psram_pins_taken=True):
    """Why these (role, gpio) pairs cannot all be driven on this chip, or None."""
    seen = {}
    for role, pin in used:
        if pin in seen and "touch rst" not in (role, seen[pin]):
            return f"GPIO {pin} is given to both {seen[pin]} and {role}"
        seen[pin] = role
    for role, pin in used:
        why = reserved_reason(table, chip_key, pin, psram_pins_taken)
        if why:
            return f"{role} on GPIO {pin} is {why}"
    return None


def psram_mode_of(entry):
    """The board file's `psram_mode` for the catalogue's stated PSRAM type, or None."""
    return {"octal": "oct", "quad": "quad"}.get((entry.get("module") or {}).get("psram_type"))


def takes_psram_pins(entry):
    """Whether the chip's PSRAM bus is the PSRAM's: on an S3 only with stated octal PSRAM, whose image alone holds GPIO 33-37
    (HW-94); on a classic ESP32 when its module uses GPIO 16/17, since the esp32 image enables no PSRAM. Other chips keep it."""
    if entry["mcu"] == "ESP32-S3":
        return psram_mode_of(entry) == "oct"
    names = " ".join(str(name) for name in [entry["id"], entry.get("board"), *(entry.get("aliases") or [])])
    return entry["mcu"] != "ESP32" or bool((entry.get("module") or {}).get("psram") or PSRAM_MODULE.search(names))


def pins_in_use(shown, data, touch):
    used = [(role, pin) for role, pin in shown.items() if pin >= 0] + [("data", pin) for pin in data or []]
    if touch:
        used += [("touch " + role, touch[role]) for role in ("sda", "scl", "rst", "int", "cs", "sck", "mosi") if role in touch]
        used += [("touch miso", touch["miso"])] if "sck" in touch else []   # else the panel's own MISO
    return used


def entry_problem(entry, support):
    """Why an entry cannot become a board file before its pins are looked at, or None."""
    why = ("a driver board with no panel (driver_only)" if entry.get("driver_only") else None) or controller_problem(entry, support) or window_problem(entry)
    ident = str(entry["id"])
    if not why and re.sub(r"[^A-Za-z0-9._-]", "", ident) != ident:
        why = "id is not a plain word"
    return why


def candidate(entry, table, support, taken):
    """(record, None) for an entry that makes a whole experimental board, else (None, why not)."""
    why = entry_problem(entry, support)
    expander, expander_why = (None, None) if why else expander_of(entry, support.oracle)
    pins, why = (None, why) if why else display_pins(entry, expander)
    why = expander_why if why and expander_why else why   # a pin missing because its expander is not driven says so
    why = why or wiring_problem(entry, support.oracle)
    if why:
        return None, why
    scan, why = scan_of(entry, expander)
    why = why or expander_why
    if why:
        return None, why
    shown, data = pins
    touch, touch_note = openable_touch(entry, shown, support)
    extra = {"scan": scan, "coprocessor": coprocessor_of(entry), "supplies": supplies_of(entry), "expander": expander}
    why = pins_problem(entry, pins_in_use(shown, data, touch), extra, table)
    if why:
        return None, why
    extra["led"] = led_beside(entry, pins_in_use(shown, data, touch), extra, table)
    extra["relays"] = relays_beside(entry, pins_in_use(shown, data, touch), extra, table)
    extra["clock"] = clock_of(entry, touch)
    extra["rails"], why = rails_of(entry, touch)
    if why:
        return None, why
    extra["light"] = light_beside(entry, pins_in_use(shown, data, touch), extra, table)
    extra["knob"] = knob_beside(entry, pins_in_use(shown, data, touch), extra, table)
    return build_record(entry, shown, data, touch, touch_note, taken) | extra, None


def openable_touch(entry, shown, support):
    """(touch dict, why not) as touch_of gives it, less a part the image cannot open on this chip and bus."""
    touch, note = touch_of(entry, shown, support.oracle)
    blocked = support.result_of_entry(entry)["touch_blocked"] if touch else []
    return (None, f"the panel image cannot open it ({blocked[0]['node']})") if blocked else (touch, note)


def pins_problem(entry, used, extra, table):
    """Why the display, touch, coprocessor, supply and init pins cannot all be this chip's, or None; init lines may be data lines."""
    used = used + [("coprocessor " + line, pin) for line, pin in (extra["coprocessor"] or {"pins": {}})["pins"].items()]
    used += [("power enable", gpio) for gpio, _ in extra["supplies"]]
    expander, taken = extra["expander"], {pin for _, pin in used}
    used += [(f"expander {line}", expander[line]) for line in ("sda", "scl") if expander and expander[line] not in taken]
    init = [("init " + role, pin) for role, pin in zip(("cs", "sck", "mosi"), extra["scan"].get("init_spi") or []) if pin >= 0]
    chip, psram = chip_key(entry["mcu"]), takes_psram_pins(entry)
    return pin_use_problem(used, chip, table, psram) or pin_use_problem(init, chip, table, psram)


def flash_of(entry):
    """(MB, source) the entry states for its flash: the corpus's module.flash_mb, else a part number in its names, else (None, None)."""
    stated = (entry.get("module") or {}).get("flash_mb")
    if int_pin(stated) and stated > 0:
        return stated, "corpus module.flash_mb"
    sys.path.insert(0, str(ROOT / "tools"))
    import boardsite
    found = boardsite.part_flash_mb(" ".join(str(name) for name in [entry["id"], entry.get("board"), *(entry.get("aliases") or [])]))
    return (found, "part number in the names") if found else (None, None)


def size_of(entry):
    """(width, height, citation) of the active area the catalogue states, or None."""  # @req HW-11 @req HW-82
    panel = entry.get("panel") or {}
    if not all(isinstance(panel.get(key), (int, float)) for key in ("width_mm", "height_mm")):
        return None
    cited = next((f"{key.removeprefix('datasheet:')}, {paths['panel.width_mm']}" for key, paths in (entry.get("provenance") or {}).items()
                  if isinstance(paths, dict) and "panel.width_mm" in paths), None)
    return panel["width_mm"], panel["height_mm"], cited


def facts_of(panel):
    """The display facts the catalogue entry declares, with where each came from; a fact it lacks is absent. @req HW-109"""
    return {key: panel[key] for key in FACT_KEYS if panel.get(key) is not None}


SENSED_FACTS = ("charging", "external")   # @req PWR-14: the battery facts a catalogue entry states as a pin, in bsense='s order


def battery_sense_of(entry):
    """{fact: (pin, level, source)} of the catalogue's charger status and external-power pins, each with the document citing it."""
    battery = entry.get("battery") or {}
    cited = {path: key.removeprefix("vendor:") for key, paths in (entry.get("provenance") or {}).items() if isinstance(paths, dict) for path in paths}
    return {fact: (battery[fact]["pin"], battery[fact]["level"], cited.get(f"battery.{fact}", "catalogue"))
            for fact in SENSED_FACTS if isinstance(battery.get(fact), dict) and isinstance(battery[fact].get("pin"), int)}


def flips_of(entry, touch):
    """The corpus's hand-written flips: the picture's, and those the touch alone needs (HW-191)."""
    stated = (entry.get("touch") or {}).get("flipped") or [] if touch else []
    return {"flips": [key for key in ORIENTATION_FLAGS if entry["panel"].get(key) is True], "touch_flipped": [key for key in ORIENTATION_FLAGS if key in stated]}


def chip_revision_of(entry):
    """The silicon's major revision a catalogue entry states (`module.chip_revision`), or None. @req HW-208"""
    revision = (entry.get("module") or {}).get("chip_revision")
    return revision if isinstance(revision, int) and not isinstance(revision, bool) else None


def build_record(entry, shown, data, touch, touch_note, taken):
    panel, ident = entry["panel"], str(entry["id"])
    names = [str(alias) for alias in entry.get("aliases") or []]
    vendor = plain(entry.get("vendor") or "generic")
    flash_mb, flash_source = flash_of(entry)
    short = panel_id(ident, taken)
    taken.add(short)   # two long ids cut to one word would share a panel id
    return {"id": short, "catalogue_id": ident, "vendor": vendor,
            "name": title_of(entry.get("board") or (names[0] if names else None), vendor, LIBRARY_SETUP_PREFIX.sub("", ident)),
            "chip": entry["mcu"], "flash_mb": flash_mb, "flash_source": flash_source, "psram_mode": psram_mode_of(entry),
            "chip_revision": chip_revision_of(entry), "bus": panel["bus"], "controller": panel["controller"].strip(),
            "width": panel["width"], "height": panel["height"], "pins": shown, "data": data, "touch": touch,
            "backlight_active": entry["backlight_active"] if entry.get("backlight_active") in ("high", "low") else None,
            "offset": window_of(panel), "size": size_of(entry), "facts": facts_of(panel), "invert": panel.get("invert") if isinstance(panel.get("invert"), bool) else None,
            "rgb_order": panel.get("rgb_order") if panel.get("rgb_order") in ("rgb", "bgr") else None, "battery_sense": battery_sense_of(entry),
            **flips_of(entry, touch),
            "sources": sources_of(entry), "rank": source_rank(entry), "touch_note": touch_note,
            "conflict_on": [str(role) for role in entry.get("conflict_on") or []], "names": names}


def signature(record):
    """What makes two records one board; an RGB or DSI panel's timing is its driver, so it counts too, and so does the
    silicon revision, which picks another image (HW-208)."""
    scan = record.get("scan") or {}
    return json.dumps([record["chip"], record["bus"], record["controller"].upper(), record["width"], record["height"],
                       sorted(record["pins"].items()), record["data"], sorted((record["touch"] or {}).items()),
                       sorted((scan.get("timing") or {}).items()), sorted((scan.get("dsi") or {}).items()),
                       record.get("expander"), record.get("chip_revision")], sort_keys=True)


def name_key(record):
    """The id and the model numbers the sources call a board by: one-word aliases with a digit."""
    models = [alias for alias in record["names"] if " " not in alias.strip() and len(alias) >= 5 and re.search(r"\d", alias)]
    return {re.sub(r"[^a-z0-9]", "", text.lower()) for text in [LIBRARY_SETUP_PREFIX.sub("", record["catalogue_id"])] + models}


def hand_written(root):
    """{id: (bus, panel pins, [controller, width, height]) or None} of boards/*.yml, so a catalogue entry for a board already on file is not a second one."""
    out = {}
    for path in sorted((root / "boards").glob("*.yml")):
        try:
            board = yaml.load(path.read_text(), Loader=LOADER) or {}
        except yaml.YAMLError:
            board = {}
        panel = board.get("panel") or {}
        pins = sorted((role, pin) for role, pin in (panel.get("pins") or {}).items()
                      if isinstance(pin, int) and pin >= 0 and role != "backlight_active")
        ident = board.get("id") or next(iter(re.findall(r"^# id: (\S+)", path.read_text(), re.M)), None)
        if ident:
            out[ident] = (panel.get("interface"), pins, [str(panel.get("controller")).upper(), panel.get("width"), panel.get("height")]) if pins else None
    return out


def left_out_of(entry, why):
    """The listing of a catalogue entry that makes no board file."""
    panel = entry.get("panel") or {}
    names = [str(alias) for alias in entry.get("aliases") or []]
    vendor = plain(entry.get("vendor") or "generic")
    return {"id": str(entry["id"]), "vendor": vendor,
            "name": title_of(entry.get("board") or (names[0] if names else None), vendor, str(entry["id"])),
            "chip": entry.get("mcu") if isinstance(entry.get("mcu"), str) else None, "bus": panel.get("bus"),
            "controller": str(panel["controller"]) if panel.get("controller") else None,
            "width": panel.get("width"), "height": panel.get("height"), **fact_columns(facts_of(panel)),
            "why": why, "sources": sources_of(entry)[:1]}


def fact_columns(facts):
    """Every fact key, None where the catalogue does not declare it, so a record's columns never vary."""
    return {key: facts.get(key) for key in FACT_KEYS}


def left_out_record(record, why):
    return {key: record[key] for key in ("name", "vendor", "chip", "bus", "controller", "width", "height")} \
        | fact_columns(record["facts"]) | {"id": record["catalogue_id"], "why": why, "sources": record["sources"][:1]}


def find_twin(record, offered):
    """The offered board this record lists again, noting on it where a same-named board's pins differ."""
    same = next((board for board in offered.values() if signature(board) == signature(record)), None)
    if same:
        return same
    named = next((board for board in offered.values() if name_key(board) & name_key(record)), None)
    if named:
        differs = sorted(role for role in ROLES[record["bus"]] if record["pins"].get(role) != named["pins"].get(role))
        named.setdefault("disagrees", []).append({"id": record["id"], "roles": differs or ["touch"]})
    return named


def same_model(record, twin):
    """The two listings' names share a model number of at least eight characters (`2432s028r` in `cyd_2432s028r`)."""
    pairs = ((mine, theirs) for mine in name_key(record) for theirs in name_key(twin))
    return any(len(match) >= 8 and re.search(r"\d", match) for match in (longest_common(mine, theirs) for mine, theirs in pairs))


def longest_common(first, second):
    found = difflib.SequenceMatcher(None, first, second, autojunk=False).find_longest_match(0, len(first), 0, len(second))
    return first[found.a:found.a + found.size]


def light_for_twin(record, twin):
    """A listing's light sensor for the twin it merges into when both name the same model and the twin's display and touch leave
    its pins free; a library setup shared by several boards does not take one board's sensor. @req DEV-69"""
    light = record.get("light")
    held = {pin for pin in twin["pins"].values() if isinstance(pin, int) and pin >= 0}
    if not light or light["adc"] in held or (light["power"] or {}).get("gpio") in held or not same_model(record, twin):
        return None
    return light


def refusal(record, offered, hand):
    """Why a record that lists no offered board is still not offered, or None."""
    if record["id"] in hand:
        return "a hand-written board file has this id"
    own = sorted((role, pin) for role, pin in record["pins"].items() if pin >= 0)
    glass = [record["controller"].upper(), record["width"], record["height"]]   # one driver board carries several panels
    same = next((ident for ident, shape in hand.items() if shape and shape[0] == record["bus"] and list(shape[1]) == own and list(shape[2]) == glass), None)
    if same:
        return f"the same board as hand-written {same}"
    return "its shortened id is taken by another board" if record["id"] in offered else None


def merge_duplicates(kept, hand, published=frozenset()):
    """({id: record}, [left-out listing]) from the candidates, best source first; a board already published under its
    id keeps its file when a better-ranked new listing of the same board arrives, which becomes its alias."""
    offered, left_out = {}, []
    for record in sorted(kept, key=lambda record: (record["rank"], record["id"])):
        twin = find_twin(record, offered)
        if twin and record["id"] in published and twin["id"] not in published and signature(twin) == signature(record):
            del offered[twin["id"]]
            record, twin = twin, record
            offered[twin["id"]] = twin
        why = None if twin else refusal(record, offered, hand)
        if twin:
            twin["facts"] = {**record["facts"], **twin["facts"]}   # a fact only the twin's listing states
            twin["light"] = twin.get("light") or light_for_twin(record, twin)
            twin.setdefault("also_listed_as", []).append(record["catalogue_id"])
            twin["sources"] = twin["sources"] + [url for url in record["sources"] if url not in twin["sources"]]
        elif why:
            left_out.append(left_out_record(record, why))
        else:
            offered[record["id"]] = record
    return offered, left_out


def published_ids(root):
    """Ids the install page has offered (PUBLISHED_IDS): a better-ranked listing of the same board does not take them over."""
    path = root / PUBLISHED_IDS
    return set(path.read_text().split()) if path.exists() else set()


DOCUMENTS = {}   # the reference catalogue takes about a second to parse; a run reads it for the support results, the plan and the board pages


def stamped(paths):
    return tuple((str(path), path.stat().st_mtime_ns) for path in sorted(paths) if path.is_file())


def catalogue_document(root=ROOT):
    """The reference catalogue at `root`, parsed once while its files are unchanged; callers read it and never edit it."""
    key = (str(root), stamped((root / "boards" / "reference").rglob("*")))
    if key not in DOCUMENTS:
        sys.path.insert(0, str(Path(__file__).resolve().parent / "harvest_boards"))
        import store
        reference = root / "boards" / "reference"
        parse = lambda: store.load_corpus(reference)   # noqa: E731
        DOCUMENTS[key] = derived_cache.cached("corpus", [reference, Path(store.__file__)], parse) if root == ROOT else parse()   # a scratch tree is parsed, never kept
    return DOCUMENTS[key]


PLANS = {}   # a run asks for the plan of one unchanged tree several times (page, board pages, catalogue); each costs about a second


def inputs_signature(root):
    """Every file the plan reads, with its modification time: a changed input is a new plan."""
    return stamped([*(root / "boards").glob("*.yml"), *(root / "boards" / "reference").rglob("*"), root / "panel" / "main" / "setup_pins.h", root / PUBLISHED_IDS])


def plan(support=None, root=ROOT):
    """(offered {id: record}, left_out [listing]) for the catalogue at `root`, deterministic. `support`: hwsupport.support(), what the firmware drives."""
    if support is None:
        sys.path.insert(0, str(ROOT / "tools"))
        import hwsupport
        support = hwsupport.support()
    key = (str(root), id(support), inputs_signature(root))
    if key not in PLANS:
        tree = sys.modules.get("hwsupport") and sys.modules["hwsupport"].SUPPORTS.get("tree")
        named = hashlib.sha256(repr(key[::2]).encode()).hexdigest()[:16]   # id(support) is per process; only the tree's own Support is shared
        PLANS[key] = derived_cache.shared(f"plan-{named}", lambda: planned_from(support, root)) if support is tree else planned_from(support, root)
    return PLANS[key]


def planned_from(support, root):
    table = reserved_pins(root)
    entries = catalogue_document(root)["boards"]
    hand = hand_written(root)
    taken = {str(entry["id"]) for entry in entries} | set(hand)
    kept, left_out = [], []
    for entry in sorted(entries, key=lambda entry: str(entry["id"])):
        record, why = (None, "a hand-written board file has this id") if str(entry["id"]) in hand else candidate(entry, table, support, taken)
        if record is None:
            left_out.append(left_out_of(entry, why))
        else:
            kept.append(record)
    offered, more = merge_duplicates(kept, hand, published_ids(root))
    return offered, sorted(left_out + more, key=lambda item: item["id"])


def pin_text(value):
    return "none" if value < 0 else str(value)


def identity_lines(record):
    lines = HEADER + [f"id: {record['id']}"]
    lines += [f"catalogue_id: {record['catalogue_id']}"] if record["catalogue_id"] != record["id"] else []
    lines += [f"name: {record['name']}", f"vendor: {record['vendor']}"] + [
        f"{key}: {record['facts'][key]}" for key in FACT_KEYS[:4] if key in record["facts"]]
    lines += ["experimental: true",
              "confirmations: 0   # corner-touch confirmations reported; promotion reads this",
              f"source: {record['sources'][0] if record['sources'] else 'none'}"]
    if len(record["sources"]) > 1:
        lines += ["also_sources:"] + [f"  - {url}" for url in record["sources"][1:]]
    if record.get("also_listed_as"):
        lines.append("also_listed_as: [" + ", ".join(sorted(record["also_listed_as"])) + "]")
    if record.get("disagrees") or record["conflict_on"]:
        lines.append("disagrees:")
        lines += [f"  - {{id: {other['id']}, roles: [{', '.join(other['roles'])}]}}" for other in record.get("disagrees", [])]
        lines += [f"  - {{id: catalogue, roles: [{', '.join(record['conflict_on'])}]}}"] if record["conflict_on"] else []
    return lines


def colour_flag_lines(record):
    """invert, rgb_order and the picture's flips, as the corpus states them."""
    lines = [f"  invert: {'true' if record['invert'] else 'false'}"] if record["invert"] is not None else []
    lines += [f"  rgb_order: {record['rgb_order']}"] if record["rgb_order"] else []
    return lines + [f"  {key}: true" for key in record.get("flips", [])]


def panel_lines(record):
    lines = ["", "panel:", f"  width: {record['width']}", f"  height: {record['height']}",
             f"  interface: {record['bus']}", f"  controller: {record['controller']}", "  unverified: true"]
    lines += [f"  {key}: {record['facts'][key]}" for key in FACT_KEYS[4:] if key in record["facts"]]
    if record["size"]:
        width, height, cited = record["size"]
        lines += [f"  width_mm: {width}", f"  height_mm: {height}"] + ([f"  size_source: {cited}"] if cited else [])
    if record["offset"]:
        lines.append(f"  offset: [{record['offset'][0]}, {record['offset'][1]}]")
    lines += colour_flag_lines(record)
    lines.append("  pins:")
    for role in ROLES[record["bus"]] + (("miso", "busy") if record["bus"] == "spi" else ()):
        if role in record["pins"]:
            lines.append(f"    {role}: {pin_text(record['pins'][role])}")
    if record["data"]:
        lines.append("    data: [" + ", ".join(str(line) for line in record["data"]) + "]")
    init = record["scan"].get("init_spi")
    if init:   # a cs of -1 is on the expander (HW-201)
        lines.append("    init_spi: {" + ", ".join(f"{role}: {pin}" for role, pin in zip(("cs", "sck", "mosi"), init) if pin >= 0) + "}")
    if record["backlight_active"]:
        lines.append(f"    backlight_active: {record['backlight_active']}")
    return lines + scan_lines(record["scan"])


def scan_lines(scan):
    """An RGB or DSI panel's init source, link and timing, in the board-file names mksite and boardnvs read."""
    lines = [f"  init_source: {plain(scan['init'])}"] if scan.get("init") else []
    timing = scan.get("timing")
    if not timing:
        return lines
    if "dsi" in scan:
        ldo = scan["dsi"]["phy_ldo"]
        lines += ["  dsi:", f"    lanes: {scan['dsi']['data_lanes']}", f"    lane_mbps: {scan['dsi']['lane_bitrate_mbps']}",
                  f"    dphy_ldo: {{channel: {ldo['channel']}, mv: {ldo['mv']}}}", "  timing:"]
        return lines + [f"    {key}: {timing[key]}" for key in TIMING]
    lines += ["  timing:"] + [f"    {key.replace('_width', '').replace('_porch', '')}: {timing[key]}" for key in TIMING]
    return lines + [f"    {axis}sync_active_low: {'false' if timing[axis + 'sync_idle_low'] else 'true'}" for axis in "hv"] + [
        f"    pclk_active_neg: {'true' if timing['pclk_active_neg'] else 'false'}"]


def supply_lines(record):
    return ["", "power_enable:   # @req HW-83"] + [f"  - {{gpio: {gpio}, level: {level}}}" for gpio, level in record["supplies"]] \
        if record["supplies"] else []


def led_lines(record):
    led = record["led"]
    return ["", "leds:   # @req HW-172", "  - {kind: rgb, r: %d, g: %d, b: %d, active: %s}" % (*led["pins"], led["active"])] if led else []


def relay_lines(record):
    return ["", "relays:   # @req HW-172"] + ["  - {gpio: %d, active: %s}" % (relay["gpio"], relay["active"]) for relay in record["relays"]] \
        if record["relays"] else []


def battery_lines(record):
    """The charger's pins as board-file battery facts (HW-183), each with its source on the line; mksite makes bsense= of them."""
    sensed = record.get("battery_sense") or {}
    return ["", "battery:   # @req PWR-14"] + [f"  {fact}: {{pin: {pin}, level: {level}}}   # {source}" for fact, (pin, level, source) in sensed.items()] \
        if sensed else []


def knob_lines(record):
    knob = record.get("knob")
    if not knob:
        return []
    press = knob["press"]
    return ["", "buses:   # @req HW-42", f"  encoder: {{a: {knob['a']}, b: {knob['b']}, edges_per_click: {knob['edges']}}}"] \
        + ([f"  knob_press: {press}", "", "keys:", "  - {pin: knob_press, role: act}"] if press is not None else [])


def light_lines(record):
    light = record.get("light")
    if not light:
        return []
    facts = [f"name: light, kind: {light['kind']}, adc: {light['adc']}"] + [f"{key}: {light[key]}" for key in ("load_ohms", "pull_up_ohms") if light[key]]
    facts += [f"power: {{gpio: {light['power']['gpio']}, level: {light['power']['level']}}}"] if light["power"] else []
    return ["", "sensors:   # @req DEV-69", f"  - {{{', '.join(facts)}}}"]


def expander_lines(record):
    """The io_expander (HW-67) on the touch pair, else on a `buses:` entry of its own (HW-48)."""
    expander, touch = record["expander"], record["touch"] or {}
    if not expander:
        return []
    on_touch = (touch.get("sda"), touch.get("scl")) == (expander["sda"], expander["scl"])
    lines = [] if on_touch else ["", "buses:   # @req HW-48", f"  expander: {{sda: {expander['sda']}, scl: {expander['scl']}}}"]
    lines += ["", "io_expander:   # @req HW-67", f"  chip: {expander['chip']}", f"  bus: {'touch' if on_touch else 'expander'}"]
    lines += [f'  addr: "{expander["address"]}"'] if expander["address"] else []
    lines += [f"  {role}: {pin}" for role, pin in expander["pins"].items()]
    lines += [f"  active_low: [{', '.join(expander['low'])}]"] if expander["low"] else []
    return lines + (["", "expander_hold:   # @req HW-67"] + [f'  - {{addr: "{expander["address"]}", pin: {hold["pin"]}, level: {"high" if hold["level"] else "low"}}}'
                                                      for hold in expander["holds"]] if expander["holds"] else [])


def part_lines(record):
    """The clock and the power chip's display rail as `peripherals:` on the touch pair. @req DEV-43 @req HW-285"""
    parts = [(name, record.get(key)) for name, key in (("rtc", "clock"), ("display_rail", "rails"))]
    lines = [f'  - {{name: {name}, driver: {part["driver"]}, bus: touch, addr: "{part["addr"]}"}}' for name, part in parts if part]
    return ["", "peripherals:   # @req DEV-43", *lines] if lines else []


def coprocessor_lines(record):
    coprocessor = record["coprocessor"]
    if not coprocessor:
        return []
    if coprocessor.get("transport") == "uart":   # @req DEV-70
        return ["", "coprocessor:", f"  chip: {coprocessor['chip']}", "  transport: uart", f"  framing: {boardgen.LINK_FRAMING}",
                f"  baud: {boardgen.LINK_BAUD}"] + [f"  {line}: {pin}" for line, pin in coprocessor["pins"].items()]
    return ["", "coprocessor:", f"  chip: {coprocessor['chip']}", "  transport: sdio", "  pins:"] + [
        f"    {line}: {pin}" for line, pin in coprocessor["pins"].items()]


def touch_lines(record):
    touch = record["touch"]
    if not touch:
        return ["", f"# no touch: {record['touch_note']}"] if record["touch_note"] else []
    lines = ["", "touch:", f"  controller: {touch['controller']}", f"  bus: {touch['bus']}", "  unverified: true"]
    lines += ["  flipped: [" + ", ".join(record["touch_flipped"]) + "]"] if record.get("touch_flipped") else []   # @req HW-191
    lines += ["  pins:"]
    return lines + [f"    {role}: {touch[role]}" for role in ("sda", "scl", "cs", "sck", "mosi", "miso", "irq", "rst", "int") if role in touch]


def image_class_of(record):
    """The published image the board takes, from its chip, flash, PSRAM and revision (boardgen.image_class). @req HW-94"""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    return boardgen.image_class({"mcu": {"chip": record["chip"], "flash_mb": record["flash_mb"],
                                         "psram_mode": record["psram_mode"], "chip_revision": record.get("chip_revision")}})


def render(record):
    lines = identity_lines(record) + panel_lines(record) + touch_lines(record)
    mcu = [f"  flash_mb: {record['flash_mb']}", f"  flash_source: {record['flash_source']}"] if record["flash_mb"] else []
    mcu += [f"  psram_mode: {record['psram_mode']}"] if record["psram_mode"] else []
    mcu += [f"  chip_revision: {record['chip_revision']}"] if record.get("chip_revision") is not None else []   # @req HW-208
    image = image_class_of(record)
    mcu += [f"  image_class: {image}"] if image else []
    return "\n".join(lines + ["", "mcu:", f"  chip: {record['chip']}"] + mcu + ["  unverified: true"] + supply_lines(record) + led_lines(record) + relay_lines(record)
                     + battery_lines(record) + light_lines(record) + knob_lines(record) + expander_lines(record) + coprocessor_lines(record) + part_lines(record) + [""])


def catalogue(support=None, root=ROOT):
    """The importable artifact: every board the catalogue yields, offered or left out, with its setup line, source and status."""
    sys.path.insert(0, str(ROOT / "tools"))
    import hwsupport
    import boardsite
    support = support or hwsupport.support()
    offered, left_out = plan(support, root)
    boards = []
    for ident, record in sorted(offered.items()):
        board = boardsite.read_board_text(render(record))
        result = support.result_of(board)
        borrowed, drivers = result["verdict"] == "borrowed", boardsite.experimental_drivers(result)
        boards.append({"id": ident, "catalogue_id": record["catalogue_id"], "name": record["name"], "maker": record["vendor"],
                       "chip": record["chip"], "image_class": image_class_of(record), "experimental_drivers": drivers,   # @req HW-274: its -exp image
                       "bus": record["bus"], "controller": record["controller"],
                       "width": record["width"], "height": record["height"], **fact_columns(record["facts"]), "status": "experimental", "confirmations": 0, "borrowed": borrowed,
                       "source": record["sources"][0] if record["sources"] else None, "sources": record["sources"],
                       "also_listed_as": sorted(record.get("also_listed_as", [])), "disagrees": record.get("disagrees", []),
                       "setup": boardsite.board_setup(board, unverified_ok=True)})
    return {"format": "board-catalogue", "v": 1, "origin": "boards/reference/esp32-display-pinmaps.yaml",
            "boards": boards, "left_out": left_out}


def board_files(offered):
    """[(file name, board file text)] of each offered board, in the order a directory listing of the files would give."""
    return sorted((f"{ident}.yml", render(record)) for ident, record in offered.items())


def install_inputs(read_board_text, support, root=ROOT):
    """(the experimental boards as `read_board_text` reads them, the catalogue entries left out) for the install page."""
    offered, left_out = plan(support, root)
    return [board for board in (read_board_text(text) for _, text in board_files(offered)) if board.get("id")], left_out


def listed_facts(offered, left_out, root=ROOT):
    """{id: facts} for every board the install page lists once: hand-written files, generated ones, the entries left out. @req HW-109"""
    listed = {}
    for path in sorted((root / "boards").glob("*.yml")):
        board = yaml.load(path.read_text(), Loader=LOADER) or {}
        panel = board.get("panel") or {}
        listed[board.get("id") or path.stem] = {key: (board if key.startswith("diagonal") else panel).get(key) for key in FACT_KEYS}
    for item in left_out:
        listed.setdefault(item["id"], fact_columns(item))
    for ident, record in offered.items():
        listed[ident] = fact_columns(record["facts"])
    return listed


def facts_report(listed):
    print(f"display facts over {len(listed)} listed boards:")
    for field in ("diagonal_inch", "shape", "tech"):
        sources = {}
        for facts in listed.values():
            if facts[field] is not None:
                sources[facts[f"{field}_source"]] = sources.get(facts[f"{field}_source"], 0) + 1
        print(f"  {field:14s}{sum(sources.values()):4d}  " + ", ".join(f"{source} {count}" for source, count in sorted(sources.items())))


def report(root=ROOT, listing=False):
    offered, left_out = plan(root=root)
    total = len(catalogue_document(root)["boards"])
    merged = sum(len(record.get("also_listed_as", [])) for record in offered.values())
    print(f"catalogue {total}: {len(offered)} experimental boards, {merged} merged as the same board, {len(left_out)} left out")
    reasons = {}
    for item in left_out:
        reasons.setdefault(re.sub(r"\d+|'[^']*'", "#", item["why"]), []).append(item["id"])
    for why, ids in sorted(reasons.items(), key=lambda pair: -len(pair[1])):
        print(f"  {len(ids):4d}  {why}")
    for item in left_out if listing else []:
        print(f"    {item['id']}: {item['why']}")
    facts_report(listed_facts(offered, left_out, root))


def lines(root=ROOT):
    """One "<chip key>[+psram]\\t<setup line>" per experimental board, +psram where the chip's PSRAM bus is held (an S3
    with octal PSRAM, HW-94); a board the page cannot make a line of is an error."""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardsite
    for name, text in board_files(plan(None, root)[0]):
        board = boardsite.read_board_text(text)
        line = boardsite.board_setup(board, unverified_ok=True)
        if not line:
            raise SystemExit(f"{name}: no setup line")
        held = board["mcu"]["chip"] == "ESP32-S3" and board["mcu"].get("psram_mode") == "oct"
        print(f"{chip_key(board['mcu']['chip'])}{'+psram' if held else ''}\t{line}")


def show(ident, root=ROOT):
    offered, _ = plan(root=root)
    if ident not in offered:
        raise SystemExit(f"{ident} is not an experimental board; `report --list` names what is left out")
    print(render(offered[ident]), end="")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("@req")[0].strip(), formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("command", choices=("report", "lines", "show", "catalogue"))
    parser.add_argument("argument", nargs="?", help="show: a board id; catalogue: where to write the JSON")
    parser.add_argument("--list", action="store_true", help="report: also list every entry left out")
    args = parser.parse_args()
    if args.command in ("show", "catalogue") and not args.argument:
        parser.error(f"{args.command} needs an argument")
    if args.command == "lines":
        lines()
    elif args.command == "show":
        show(args.argument)
    elif args.command == "catalogue":
        Path(args.argument).write_text(json.dumps(catalogue(), indent=1, sort_keys=True) + "\n")
    else:
        report(listing=args.list)


if __name__ == "__main__":
    main()
