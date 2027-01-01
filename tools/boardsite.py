#!/usr/bin/env python3
"""boardsite - the board files (boards/*.yml) read, the setup line each board's panel gets, and the install list
that matches boards to published builds. Moved unchanged out of mksite.py (R56); it imports nothing of imagefacts or
mksite, so it can live where the board files live."""
import functools
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import setupfields  # noqa: E402


# The page reads the chip off the device and picks the matching build,
# so one manifest and one button serve every board.
CHIP_FAMILY = {"esp32": "ESP32", "esp32s3": "ESP32-S3",
               "esp32c3": "ESP32-C3", "esp32s2": "ESP32-S2", "esp32p4": "ESP32-P4"}


def read_board(path):
    """A deliberately small YAML reader — these files are two levels deep.
    A board file that is entirely comments carries no `id`, and the page
    treats that as inert - present in the tree and deliberately not in play.
    See boards/dis03024h.yml for what that means and why."""
    return read_board_text(path.read_text())


def read_board_text(text):
    board, section = {}, None
    for raw in text.splitlines():
        line = raw.split("#")[0].rstrip()
        if not line.strip():
            continue
        m = re.match(r"^(\w+):\s*(.*)$", line)
        if m:
            key, val = m.group(1), m.group(2).strip()
            if val == "":
                section = key
                board[key] = {}
            else:
                section = None
                board[key] = parse_scalar(val)
            continue
        m = re.match(r"^\s+-\s*\{(.*)\}$", line)
        if m and section in ("keys", "power_enable", "expander_hold", "leds", "relays", "peripherals", "sensors"):   # the lists of flow maps this reader knows
            board[section] = board[section] or []
            board[section].append(flow_map(m.group(1)))
            continue
        m = re.match(r"^\s+(\w+):\s*(.*)$", line)
        if m and section and isinstance(board[section], dict):
            board[section][m.group(1)] = parse_scalar(m.group(2).strip())
    return board


def flow_map(text):
    """`a: 1, b: [x, y], c: {d: 2}` as a dict; a comma inside brackets or braces belongs to its value, kept as text."""
    items, depth, start = [], 0, 0
    for at, symbol in enumerate(text):
        depth += (symbol in "[{") - (symbol in "]}")
        if symbol == "," and depth == 0:
            items.append(text[start:at])
            start = at + 1
    pairs = (item.split(":", 1) for item in items + [text[start:]])
    return {key.strip(): parse_scalar(value.strip()) for key, value in pairs}


def parse_scalar(v):
    if v.startswith("[") and v.endswith("]"):
        return [x.strip() for x in v[1:-1].split(",") if x.strip()]
    if v in ("true", "false"):
        return v == "true"
    try:
        return int(v)
    except ValueError:
        pass
    try:
        return float(v)
    except ValueError:
        return v


ASSUMED_FLASH_MB = 4
# Flash named by a module or package part number: WROOM-1-N16R8, PICO-D4, D2WD, S3FH4R2.
PART_FLASH = ((re.compile(r"(?:WROOM|WROVER|MINI)(?:[-_ ]?\d+[A-Z]?)?[-_ ]N(\d+)(?:R\d+)?(?![0-9A-Z])", re.I), None),
              (re.compile(r"PICO[-_ ]?(?:D4|V3)", re.I), 4), (re.compile(r"D2WD", re.I), 2),
              (re.compile(r"(?:C3|S3)F[HN](\d+)", re.I), None))


def part_flash_mb(text):
    """The flash in MB a part number in `text` fixes, or None. @req HW-54"""
    for pattern, fixed in PART_FLASH:
        found = pattern.search(str(text))
        if found:
            return fixed or int(found.group(1))
    return None


def flash_of(board):
    """(MB or None, the source that says): `mcu.flash_mb`, else the part number in `mcu.module`, else nothing. @req HW-54"""
    mcu = board.get("mcu") or {}
    try:
        return int(mcu["flash_mb"]), str(mcu.get("flash_source") or "board file")
    except (KeyError, TypeError, ValueError):
        found = part_flash_mb(mcu.get("module", ""))
        return (found, f"part number {mcu['module']}") if found else (None, "assumed")


NVS_ROW_KEYS = ("key", "kind", "count", "size", "words", "range", "default", "default_from", "nvs")


def nvsimage_source():
    """nvsimage.js with its setup_fields.json require swapped for the rows themselves: a page script cannot require."""
    text = (ROOT / "tools" / "nvsimage.js").read_text()
    fields = setupfields.schema()["fields"]
    rows = [{key: row[key] for key in NVS_ROW_KEYS if key in row} for row in fields]
    swapped = re.sub(r"^const SETUP_NVS = require\(.*$", lambda _: "const SETUP_NVS = " + json.dumps(rows, separators=(",", ":")) + ";", text, flags=re.M)
    assert swapped != text, "nvsimage.js lost its SETUP_NVS require"
    return swapped


def build_target(build):
    """The targets.json name a published build was built as: its class, else its chip's own target."""
    return build.get("class") or next(target for target, family in CHIP_FAMILY.items() if family == build["chipFamily"])


def build_flash_mb(build):
    """The flash header of a published build, from plugin/targets.json."""
    target = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"].get(build_target(build))
    return target["flash_bytes"] >> 20 if target else None


def pick_build(board, builds):
    """The board file's stated image class (`mcu.image_class`, HW-94) when it is published and fits, else the largest
    build of the board's chip whose flash header fits its flash (4 MB when unknown), or None. A board that needs a driver
    only the experimental images carry (`experimental_drivers`) takes only those, and every other board never. @req HW-54 @req HW-274"""
    builds = same_kind(board, builds)
    mcu = board.get("mcu") or {}
    flash = flash_of(board)[0] or ASSUMED_FLASH_MB
    fits = [(x.get("class") == mcu.get("image_class") or build_target(x) == mcu.get("image_class"), size, not x.get("class"), x)
            for x in builds if x["chipFamily"] == mcu.get("chip") for size in [build_flash_mb(x)] if size and size <= flash]
    return max(fits, key=lambda fit: fit[:3])[3] if fits else None


def same_kind(board, builds):
    """The builds a board may be offered: the experimental images when it needs one of their drivers, else the proven ones. @req HW-274"""
    wanted = bool(board.get("experimental_drivers"))
    return [build for build in builds if bool(build.get("experimental")) == wanted]


def with_flash(builds):
    """Each build with its flash header in MB, which the flashing page picks by against the flash it measures (WEB-39)."""
    return [{**x, "flashMb": x.get("flashMb") or build_flash_mb(x)} for x in builds]


def manifest(name, builds, prompt_erase, version="1"):
    """A flash manifest in the esp-web-tools format, so other web flashers read it too; the page itself reads `builds`.

    `version` is the one read out of the image, the string the board prints on its first boot line (OTA-5). Such a flasher
    erases without asking unless `new_install_prompt_erase` is true, and holds the port ten seconds for Improv, which this
    firmware does not speak, unless `new_install_improv_wait_time` is 0. @req OTA-5 @req WEB-4
    """
    return {
        "name": name,
        "version": version,
        "new_install_prompt_erase": prompt_erase,
        "new_install_improv_wait_time": 0,
        "builds": builds,
    }


# @req WEB-16
def touch_setup(t, pin, word, panel_pins=()):
    """The setup line's touch fields: the I2C pins where wired, controller, its I2C clock (HW-64), and the reset pin a CST816 is woken by (HW-32)."""
    fields = [f"{key}={pin(t.get(name))}" for key, name in (("tsda", "sda"), ("tscl", "scl")) if pin(t.get(name)) >= 0]   # a placeholder -1 reads as a touch bus without its controller
    if t.get("controller"):
        fields.append(f"tctrl={word(t['controller'])}")
    fields += [f"thz={t['freq_hz']}"] if t.get("freq_hz") and t.get("bus") == "i2c" else []   # the flat reader lifts an SPI touch's timing.freq_hz here
    fields += [f"trst={t['rst']}"] if isinstance(t.get("rst"), int) else []
    fields += touch_flip_setup(t)
    # @req HW-64: beside its reset pin, a GT911's INT, held while reset rises, and the address it is held for.
    if "GT911" in str(t.get("controller", "")).upper() and isinstance(t.get("rst"), int) and isinstance(t.get("int"), int):
        fields += [f"tirq={t['int']}"] + ([f"tadr={int(str(t['addr']).strip(chr(34) + chr(39)), 0)}"] if t.get("addr") else [])
    # @req HW-40 @req HW-281: an SPI touch controller on the panel's bus - its CS, and the bus's MISO - or, with sck and mosi of its own, on those.
    bus = (pin(t.get("sck")), pin(t.get("mosi")))
    own = [f"tsck={bus[0]}", f"tmosi={bus[1]}"] if bus[0] >= 0 and bus != tuple(panel_pins) else []
    return fields + ([f"tcs={pin(t.get('cs'))}", f"tmiso={pin(t.get('miso'))}", *own] if t.get("bus") == "spi" else [])


def touch_flip_setup(t):
    """@req HW-191: `tswap_xy`, `tmirror_x`, `tmirror_y`, the flips the board file says the touch alone needs against the picture's."""
    flipped = t.get("flipped") or []
    flipped = re.findall(r"\w+", flipped) if isinstance(flipped, str) else flipped   # the small reader leaves a flow list as text
    return [f"t{key}=1" for key in ("swap_xy", "mirror_x", "mirror_y") if key in flipped]


def window_setup(panel):
    """@req HW-74: `gap=` from panel.offset, where the glass sits in its controller's RAM."""
    offset = panel.get("offset")
    return ["gap=" + ",".join(str(int(number)) for number in offset)] if isinstance(offset, list) and len(offset) == 2 else []


def size_setup(board):
    """@req HW-11: whole-mm `wmm`, `hmm` (the active area or pitch), else `dmm` (boardgen.diagonal_millimetres) - the composer derives it from an area - and `pxa` where pixels are not square."""
    import boardgen
    panel = board.get("panel") or {}
    diagonal = boardgen.diagonal_millimetres(board)
    sizes = [f"{key}={value}" for key, value in zip(("wmm", "hmm"), boardgen.whole_millimetres(panel)) if value]
    sizes += [f"dmm={round(diagonal)}"] if not sizes and isinstance(diagonal, (int, float)) else []
    aspect = boardgen.pixel_aspect(panel)
    return sizes + ([f"pxa={aspect}"] if aspect not in (None, 1000) else [])


def backlight_setup(panel):
    """@req HW-180. `blhz=`, where the board file states a backlight PWM."""
    return [f"blhz={panel['backlight_pwm_hz']}"] if panel.get("backlight_pwm_hz") else []


def board_setup(b, unverified_ok=False):
    """The door's `setup` line (panel_setup.c) a board file states, without
    `mac=`, composed by lumilang-tools' composer; None for a board the page cannot
    configure or the composer refuses. The picker (WEB-24) marks the
    boards whose panel or chip is unverified."""
    p, t, m = b.get("panel", {}), b.get("touch", {}), b.get("mcu", {})
    if not unverified_ok and (p.get("unverified", True) or m.get("unverified", True)):
        return None
    bus = p.get("interface")
    roles = {"i80": ("wr", "rd", "dc", "cs", "rst", "backlight"),
             "spi": ("sck", "mosi", "miso", "cs", "dc", "rst", "backlight", "busy"),
             "rgb": ("de", "vsync", "hsync", "pclk", "backlight"),
             "qspi": ("sck", "d0", "d1", "d2", "d3", "cs", "rst", "backlight"),   # @req HW-68
             "mipi_dsi": ("rst", "backlight")}.get(bus)   # @req HW-69
    rgb = {"rgb": rgb_fields, "mipi_dsi": lambda panel: dsi_fields(panel, b)}.get(bus, lambda panel: [])(p)
    if not roles or rgb is None:
        return None

    def pin(v):
        return v if isinstance(v, int) else -1

    def word(v):
        return re.sub(r"\s+", "_", str(v))

    def flag(k, on):
        return [f"{k}=1"] if on else []   # an id= line starts every flag at 0; a 0 word only spends the 440-byte body

    signals = [pin(p.get(role)) for role in roles] + [-1] * (7 - len(roles))
    if bus == "spi" and signals[7:] == [-1]:
        signals = signals[:7]   # an SPI LCD: no BUSY, the seven-pin line as before; a QSPI line keeps its eighth, the backlight
    data = [int(x) for x in p.get("data", [])]
    words = [f"id={word(b['id'])}", f"ctrl={word(p.get('controller', 'unknown'))}",
             f"bus={'dsi' if bus == 'mipi_dsi' else bus}", f"w={p.get('width', 0)}", f"h={p.get('height', 0)}",
             f"dw={len(data)}", "sig=" + ",".join(map(str, signals))]
    if data:
        words.append("data=" + ",".join(map(str, data)))
    words += flag("bl_low", p.get("backlight_active") == "low") + flag("swap_xy", p.get("swap_xy")) + flag("mirror_x", p.get("mirror_x")) \
        + flag("mirror_y", p.get("mirror_y")) + flag("bgr", p.get("rgb_order") == "bgr") + flag("invert", p.get("invert")) + backlight_setup(p) + touch_setup(t, pin, word, (pin(p.get("sck")), pin(p.get("mosi")))) + window_setup(p) \
        + size_setup(b)
    # A derived "round" lays out too: left out, the keyboard and every screen are cut at the circle; a wrong one only
    # keeps them further in. A derived "rect" is the panel's own assumption and stays out. @req HW-109
    if p.get("shape") == "round" or (p.get("shape") == "rect" and p.get("shape_source", "declared") == "declared"):
        words.append(f"shape={p['shape']}")
    return composed_line(words + rgb + keys_field(b) + expander_setup(b, t) + power_setup(b) + output_setup(b) + wake_setup(b) + part_setup(b) + battery_sense_setup(b) + light_setup(b) + coprocessor_setup(b) + knob_setup(b) + rotation_setup(p))


def composed_line(words):
    """The composer's line for `key=value` words; None when it refuses them."""
    composed = line_composer().compose_line(dict(word.split("=", 1) for word in words))
    return composed["line"] if composed["ok"] else None


@functools.lru_cache(maxsize=None)
def line_composer():
    """lumilang-tools' Python composer (HW-149); loaded when a line is composed, since the jobs that only inspect an image carry no submodule."""
    sys.path.insert(0, str(package_root("board-fingerprint") / "python"))
    import board_setup
    return board_setup


def rotation_setup(panel):
    """@req HW-70: `rotm=`, the degrees the board file says its glass is mounted turned (none for an upright one), and `rot=`,
    the degrees it shows (none where unstated)."""
    import boardgen
    if not isinstance(panel.get("rotation") or {}, (int, dict)):   # the small reader leaves a flow map as text
        return []
    _, mount, shown = boardgen.rotation_of(panel)   # @req HW-192
    return ([f"rotm={mount}"] if mount else []) + ([] if shown is None else [f"rot={shown}"])


def dsi_fields(panel, board):
    """@req HW-69: a DSI panel's `rgb=` DPI timing and `dsi=` link; None without them. The small reader flattens dsi: into p."""
    ldo = dict(re.findall(r"(channel|mv):\s*(\d+)", str(panel.get("dphy_ldo", ""))))
    keys = ("pclk_hz", "hsync_pulse_width", "hsync_back_porch", "hsync_front_porch",
            "vsync_pulse_width", "vsync_back_porch", "vsync_front_porch")
    if not all(isinstance(panel.get(key), int) for key in keys + ("lanes", "lane_mbps")):
        return None
    return ["rgb=" + ",".join(str(panel[key]) for key in keys) + ",0",
            f"dsi={panel['lanes']},{panel['lane_mbps']},{int(ldo.get('channel', 0))},{int(ldo.get('mv', 0))}"]


def coprocessor_setup(board):
    """@req HW-88 @req DEV-70: `sdio=` from a coprocessor's pins in boardgen.SDIO_LINES' order, none unless all seven are GPIOs;
    `colink=` from a COBS UART co-processor's tx and rx, none for another protocol."""
    if (board.get("coprocessor") or {}).get("transport") == "uart":
        import boardgen
        pins = boardgen.coprocessor_link_of(board["coprocessor"])
        return [f"colink={pins[0]},{pins[1]}"] if pins else []
    pins = [(board.get("coprocessor") or {}).get(line) for line in ("clk", "cmd", "d0", "d1", "d2", "d3", "reset")]
    return ["sdio=" + ",".join(map(str, pins))] if all(type(pin) is int for pin in pins) else []


def power_setup(board):
    """@req HW-83: `pwr=` from power_enable, as boardgen.power_enable_text() reads it; boardgen refuses any other shape."""
    entries = board.get("power_enable") or []
    pairs = [f"{entry['gpio']}:{1 if entry['level'] == 'high' else 0}" for entry in entries
             if isinstance(entry, dict) and type(entry.get("gpio")) is int and entry.get("level") in ("high", "low")]
    return [f"pwr={','.join(pairs)}"] if pairs and len(pairs) == len(entries) else []


def output_setup(board):
    """@req HW-172: `out=` from the board file's relays and discrete RGB LED, as boardgen.outputs_text() reads it."""
    import boardgen
    text = boardgen.outputs_text(board)
    return [f"out={text}"] if text else []


def part_setup(board):
    """@req HW-172: `part=` from the board file's peripherals that name a driver, as boardgen.parts_text() reads them."""
    import boardgen
    text = boardgen.parts_text(board)
    return [f"part={text}"] if text else []


def battery_sense_setup(board):
    """@req HW-183: `bsense=` from the battery facts, as boardgen.battery_sense_text() reads them; this reader leaves a flow map as text."""
    import boardgen
    cell = {fact: flow_map(value[1:-1]) if isinstance(value, str) and value.startswith("{") else value for fact, value in (board.get("battery") or {}).items()}
    text = boardgen.battery_sense_text({**board, "battery": cell})
    return [f"bsense={text}"] if text else []


def light_setup(board):
    """@req DEV-69: `light=` from the sensor with an `adc` pin, as boardgen.light_fields() reads it."""
    import boardgen
    sensors = [{key: flow_map(value[1:-1]) if isinstance(value, str) and value.startswith("{") else value for key, value in entry.items()}
               for entry in board.get("sensors") or [] if isinstance(entry, dict)]
    fields = boardgen.light_fields({**board, "sensors": sensors})
    return [f"light={','.join(map(str, fields))}"] if fields else []


def wake_setup(board):
    """@req HW-173: `wake=` from the board file's wake sources, as boardgen.wake_text() reads them."""
    import boardgen
    text = boardgen.wake_text(board)
    return [f"wake={text}"] if text else []


def expander_setup(b, t):
    """@req HW-67: `exp= expa= expbus= expio= explow= [expup=] [exhold=]` from io_expander and expander_hold; its bus
    is `touch` or a buses: entry."""
    e = b.get("io_expander") or {}
    if e.get("bus") == "touch":
        sda, scl = t.get("sda"), t.get("scl")
    else:   # this reader leaves a flow map as its text: {sda: 8, scl: 9}
        found = dict(re.findall(r"(sda|scl):\s*(\d+)", str((b.get("buses") or {}).get(e.get("bus"), ""))))
        sda, scl = int(found.get("sda", -1)), int(found.get("scl", -1))
    if not e.get("chip") or not all(type(v) is int and v >= 0 for v in (sda, scl)):
        return []
    roles = ("backlight", "lcd_reset", "lcd_power", "touch_reset", "lcd_init_cs", "lcd_init_sck", "lcd_init_sda")
    pins = [e[r] if type(e.get(r)) is int else -1 for r in roles]
    low = expander_low(e, roles)
    return ([f"exp={e['chip']}", f"expa={int(str(e.get('addr', 0)).strip(chr(34) + chr(39)), 0)}",
             f"expbus={sda},{scl}", "expio=" + ",".join(map(str, pins)), f"explow={low}"]
            + expander_extras(e, roles, b) + expander_touch_int(e, t))


def expander_extras(expander, roles, board):
    """@req HW-186: `expup=` from pull_up_release, `exhold=` from expander_hold and `chg=` from its entries marked `charge: true`,
    each only where a board states it."""
    pull_up = sum(1 << index for index, role in enumerate(roles)
                  if role in set(re.findall(r"\w+", str(expander.get("pull_up_release") or ""))))
    entries = [hold for hold in board.get("expander_hold") or [] if isinstance(hold, dict)]

    def text(charge):
        return ",".join(f"{str(hold.get('addr')).strip(chr(34) + chr(39)).lower()}:{hold.get('pin')}:{int(hold.get('level') == 'high')}"
                        for hold in entries if (hold.get("charge") is True) == charge)
    holds = {"exhold": text(False), "chg": text(True)}
    return ([f"expup={pull_up}"] if pull_up else []) + [f"{key}={value}" for key, value in holds.items() if value]


def expander_low(expander, roles):
    """@req HW-67: boardgen.expander_low()'s rule, resets low unless active_high; this reader may leave a list as its text."""
    low_roles, high_roles = (set(re.findall(r"\w+", str(expander.get(k) or ""))) for k in ("active_low", "active_high"))
    return sum(1 << index for index, role in enumerate(roles)
               if role in low_roles or (role in ("lcd_reset", "touch_reset") and role not in high_roles))


def expander_touch_int(expander, touch):
    """@req HW-64 @req HW-67: a GT911 reset through the expander holds its INT for the address too."""
    if (type(expander.get("touch_reset")) is not int or "GT911" not in str(touch.get("controller", "")).upper()
            or type(touch.get("int")) is not int or type(touch.get("rst")) is int):   # a GPIO reset said it already
        return []
    return [f"tirq={touch['int']}"] + ([f"tadr={int(str(touch['addr']).strip(chr(34) + chr(39)), 0)}"] if touch.get("addr") else [])


def keys_field(board):
    """@req HW-42: `keys=<gpio>,...` in role-set order, last as in panel_setup.c's field table; none unless every key has a GPIO."""
    buses, keys = board.get("buses") or {}, board.get("keys") or []
    gpios = [buses.get(k.get("pin")) for k in keys if isinstance(k, dict)]
    ok = gpios and len(gpios) == len(keys) and all(type(g) is int and 0 <= g <= 48 for g in gpios)
    return [f"keys={','.join(map(str, gpios))}"] if ok else []   # boardgen.key_gpios, by the small reader


def knob_setup(board):
    """@req HW-42: `knob=` from `buses.encoder`, as boardgen.knob_fields() reads it."""
    import boardgen
    encoder = (board.get("buses") or {}).get("encoder")
    fields = boardgen.knob_fields({"id": board.get("id"), "buses": {"encoder": flow_map(encoder[1:-1]) if isinstance(encoder, str) else encoder}})
    return [f"knob={','.join(map(str, fields))}"] if fields else []


def rgb_fields(p):
    """`rgb=` timing and `ispi=` init bus; None with no pixel clock, since the
    timing is the driver. The small reader flattens pins: and timing: into p."""
    if not isinstance(p.get("pclk_hz"), int):
        return None
    # Flags as panel_setup.c reads them: idle low = not active low.
    flags = ((0 if p.get("hsync_active_low") else 1) | (0 if p.get("vsync_active_low") else 2)
             | (8 if p.get("pclk_active_neg") else 0))
    out = ["rgb=" + ",".join(str(int(p.get(k, 0))) for k in (
        "pclk_hz", "hsync_pulse", "hsync_back", "hsync_front",
        "vsync_pulse", "vsync_back", "vsync_front")) + f",{flags}"]
    spi = init_spi_pins(p)
    # @req HW-31: the GDMA's guards travel with the timing; absent in the board file is off.
    out += [f"rgbrst={1 if p.get('dma_restart_vsync') else 0}", f"bb={int(p.get('bounce_lines') or 0)}"]
    return out + (["ispi=" + ",".join(map(str, spi))] if spi else [])     # @req HW-31


def init_spi_pins(p):
    """cs, sck, sda of a `pins.init_spi` the small reader left as text; -1 for a cs on the expander (HW-201)."""
    text = p.get("init_spi")
    if isinstance(text, str):
        lines = dict(re.findall(r"(\w+):\s*(\d+)", text))
        if all(line in lines for line in ("sck", "mosi")):
            return [int(lines.get("cs", -1)), int(lines["sck"]), int(lines["mosi"])]
    return None


def board_manifests(board, panel_builds, dev_builds, hidden, version):
    """install-<id>.json (and -dev) holding only this board's chip's build, so
    the installer refuses any other chip unwritten; {} when none is built.
    `classes` holds every build of that chip with its flash header, which the flashing page picks from by the flash it
    measures (WEB-39)."""
    out = {}
    # @req WEB-16 - the channel is the key the board will trust; Production is the default.
    for key, builds, suffix, label in (("manifest", panel_builds, "", ""),
                                       ("devManifest", dev_builds, "-dev", " (dev)")):
        build = pick_build(board, builds)
        if build:
            out[key] = f"install-{board['id']}{suffix}.json"
            classes = with_flash(x for x in same_kind(board, builds) if x["chipFamily"] == build["chipFamily"])
            (hidden / out[key]).write_text(json.dumps(
                {**manifest(str(board.get("name", board["id"])) + label, [build], True, version=version or "1"), "classes": classes},
                indent=2) + "\n")
    return out if "manifest" in out else {}


def inch_of(b):
    dmm = (b.get("panel") or {}).get("diagonal_mm")
    return round(dmm / 25.4, 1) if isinstance(dmm, (int, float)) else b.get("diagonal_inch")


def facts_source(**facts):
    """The listing's `factsSource`: how each present display fact was reached; each argument is (value, source). @req HW-109"""
    return {name: source for name, (value, source) in facts.items() if value is not None and source}


def pick_entry(b):
    """What the picker shows of a board: name, size, chip, parts."""
    p, m = b.get("panel") or {}, b.get("mcu") or {}
    inch = inch_of(b)
    return {"id": b["id"], "name": str(b.get("name", b["id"])), "w": p.get("width"),
            "h": p.get("height"), "inch": inch, "inchMarketed": b.get("diagonal_marketed"), "chip": m.get("chip"), "shape": p.get("shape"), "tech": p.get("tech"),
            "factsSource": facts_source(inch=(inch, b.get("diagonal_inch_source")), shape=(p.get("shape"), p.get("shape_source")),
                                        tech=(p.get("tech"), p.get("tech_source"))),
            "bus": p.get("interface"), "controller": str(p.get("controller", "unknown")),
            "touch": (b.get("touch") or {}).get("controller"),
            "unverified": bool(p.get("unverified") or m.get("unverified"))}


PICK_WHY = {"inert": "This board file is inert: it is the answer key the probe is scored against, "
                     "so the page does not hand it out.",
            "driver": "The panel image does not yet drive a {ctrl} on {bus} from a configuration line.",
            "nobuild": "This build has no panel image for {chip}{own}.",
            "busy": "This e-paper needs a BUSY pin, and the board data names none.",
            "epaper_memory": "This e-paper cannot be installed yet: the panel software keeps its picture in extra memory (PSRAM), "
                             "and its image for this board uses none."}


def pick_status(inert, driven_line):
    """ready (a setup line the image drives), or None: no image carries a board of its own (HW-1)."""
    return "ready" if driven_line and not inert else None


def setup_record(board, line):
    """What fetchSetup returns for a board: its line and where it came from. WEB-31 moves this behind the board service."""
    return {"setup": line, "source": board.get("source") or board.get("schematic"), "experimental": bool(board.get("experimental"))}


def install_entry(board, panel_builds, dev_builds, hidden, version, support):
    """(the page's entry for one board file, its setup record or None). A verified board is ready; an
    experimental one is "soon": the board service answers its line, so it is installable once that does.
    A board is offered when `support` (hwsupport.Support, WEB-24) calls it supported or borrowed, and its line leaves out a touch part the image cannot open;
    a borrowed board's entry says so, and its card names the borrowed init. @req HW-151 @req HW-162"""
    result = support.result_of(board)
    board, drivers = with_untried_drivers(board, result)
    entry, verified = pick_entry(board), is_verified(board) and not drivers
    touch_open = result["touch"] != "blocked"
    line = board_setup(board if touch_open else {**board, "touch": {}}, unverified_ok=True)
    status = pick_status(False, drivable(result, line) and not epaper_without_psram(result, board, pick_build(board, panel_builds)))
    manifests = board_manifests(board, panel_builds, dev_builds, hidden, version) if status else {}
    entry.pop("unverified")
    entry.update(support_marks(result, drivers, board.get("id")))
    entry.update(maker=str(board.get("vendor") or "Other"), touch=touch_open and bool((board.get("touch") or {}).get("controller")),
                 tier="verified" if verified else "experimental")
    if status and manifests:
        entry.update(flash_fields(board, pick_build(board, panel_builds)))
        entry.update(status=status, **manifests) if verified else entry.update(
            status="soon", source=board.get("source") or board.get("schematic"), **manifests)
        return entry, (setup_record(board, line) if verified and status == "ready" else None)
    entry.update(status="unsupported", why=unsupported_why(board, entry, panel_builds, status, result, line))
    return entry, None


def drivable(result, line):
    """A line the firmware drives: its board supported or borrowed, and an SPI e-paper's BUSY named."""
    return bool(line) and result["verdict"] in ("supported", "borrowed") and not busy_missing(result, line)


def busy_missing(result, line):
    """An SPI e-paper whose setup line names no BUSY pin: epd_panel_new refuses it at boot, and the probe's test does too. @req HW-23"""
    signals = next((word[4:].split(",") for word in line.split() if word.startswith("sig=")), [])
    return bool(result.get("epaper")) and result.get("bus") == "spi" and (len(signals) < 8 or int(signals[7]) < 0)


def psram_modes_of(build):
    """The PSRAM kinds a published build is the image for (targets.json); an experimental image has its plain twin's."""
    targets = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]
    return targets.get(build_target(build).removesuffix("-exp"), {}).get("psram_modes", [])


def epaper_without_psram(result, board, build):
    """An e-paper on an image, or on a board, without PSRAM: the panel gets no memory for its picture and draws nothing. @req HW-276"""
    if not result.get("epaper") or not build:
        return False
    modes = psram_modes_of(build)
    return modes == ["none"] or ("none" in modes and (board.get("mcu") or {}).get("psram_mb") in (0, "none"))


def with_untried_drivers(board, result):
    """(the board, marked with the untried drivers its support result needs, and those drivers) (HW-274)."""
    drivers = experimental_drivers(result)
    return ({**board, "experimental_drivers": drivers} if drivers else board), drivers


def support_marks(result, drivers, board_id):
    """The entry's fields for a borrowed init, and for drivers never run on a board by us with their comparison count (HW-274)."""
    marks = {"borrowed": True} if result["verdict"] == "borrowed" else {}
    return {**marks, "experimentalDrivers": drivers, **untried_facts(drivers, board_id)} if drivers else marks


def untried_facts(drivers, board_id=None):
    """The fewest reference implementations any of `drivers` was compared with, per language what a tester should look for on
    each, and why this board is unlikely to work where a cross-check found so (components/board_io/experimental_drivers.yml). @req HW-274"""
    import yaml
    rows = yaml.safe_load((ROOT / "components/board_io/experimental_drivers.yml").read_text())["drivers"]
    needed = [row for row in rows if any(name.upper() in driver.upper() for driver in drivers for name in row["names"])]
    return {"comparedWith": min((row["compared_with"] for row in needed), default=0),
            "lookFor": {language: " ".join(row["look_for"][language] for row in needed) for language in ("en", "de")},
            "unlikely": {language: " ".join(row["unlikely"][language] for row in needed if board_id in row.get("unlikely", {}).get("boards", []))
                         for language in ("en", "de")}}


def experimental_drivers(result):
    """The drivers (controller names) a board needs that only the experimental images carry, from hwsupport's nodes. @req HW-274"""
    return sorted({key.split(":", 1)[1].split("@")[0] for key in result.get("experimental", [])})


def unsupported_why(board, entry, panel_builds, has_image, result, line=None):
    """Why the page does not offer a board: an e-paper line without BUSY, no image of its chip, or what the firmware does not drive and the nodes it waits on."""
    if line and busy_missing(result, line):
        return PICK_WHY["busy"]
    if epaper_without_psram(result, board, pick_build(board, panel_builds)):
        return PICK_WHY["epaper_memory"]
    why = PICK_WHY["nobuild" if has_image else "driver"].format(chip=entry["chip"], ctrl=entry["controller"], bus=entry["bus"], own=flash_phrase(board, panel_builds))
    waits = "; ".join(f"{each['node']} ({each['issue']})" for each in result["blocked"])
    return why if has_image or not waits else f"{why} It waits on {waits}."


def flash_phrase(board, builds):
    """Where the flash is the reason no image fits: only for a chip that has images."""
    flash, _ = flash_of(board)
    if not any(x["chipFamily"] == (board.get("mcu") or {}).get("chip") for x in builds):
        return ""
    return f" with {flash} MB flash" if flash else " without a stated flash size"


def flash_fields(board, build):
    """What the page says of the flash behind the image it offers: the source that decided, and a line when it is a guess or the image is smaller. @req HW-54"""
    flash, source = flash_of(board)
    image = build_flash_mb(build)
    note = (f"The flash size of this board is not stated anywhere, so the image for {image} MB is offered; it also runs on a larger flash."
            if flash is None else f"The image is built for {image} MB of flash; this board has {flash} MB ({source}), and the rest stays unused."
            if image < flash else None)
    if any(part["path"].endswith("/chainload.bin") for part in build["parts"]):   # @req OTA-11
        note = " ".join(filter(None, (note, CHAIN_NOTE)))
    return {"flashSource": source, **({"flashNote": note} if note else {})}


CHAIN_NOTE = ("This image updates over the network through a loader. A board installed before it had another flash layout: "
              "this USB install moves it, once. Wi-Fi and settings stay; plugins pushed to the board are cleared.")


def is_verified(board):
    """Panel and chip both confirmed on hardware, and not a generated experimental file."""
    return not board.get("experimental") and not (board.get("panel") or {}).get("unverified", True) \
        and not (board.get("mcu") or {}).get("unverified", True)


def left_out_entry(item):
    """The page's entry for a catalogue board no board file describes: greyed, with why."""
    return {"id": item["id"], "name": item["name"], "maker": item["vendor"], "w": item["width"], "h": item["height"],
            "inch": item["diagonal_inch"], "inchMarketed": item["diagonal_marketed"], "shape": item["shape"], "tech": item["tech"],
            "factsSource": facts_source(inch=(item["diagonal_inch"], item["diagonal_inch_source"]), shape=(item["shape"], item["shape_source"]),
                                        tech=(item["tech"], item["tech_source"])),
            "chip": item["chip"], "bus": item["bus"], "controller": item["controller"] or "unknown",
            "touch": False, "tier": "experimental", "status": "unsupported", "why": item["why"][0].upper() + item["why"][1:] + "."}


def install_boards(boards, experimental, left_out, panel_builds, dev_builds, hidden, version, support):
    """Every board the install page lists (WEB-29): verified first, then experimental, then the ones this image cannot
    drive, each with the reason. Only a verified board's line travels with the page (until WEB-31); an experimental
    board's comes from the board service, so it is listed and cannot be installed from here. Returns (entries, lines)."""
    entries, lines = [], {}
    for board in boards + experimental:
        entry, record = install_entry(board, panel_builds, dev_builds, hidden, version, support)
        entries.append(entry)
        if record:
            lines[board["id"]] = record
    listed = {entry["id"] for entry in entries}
    entries += [left_out_entry(item) for item in left_out if item["id"] not in listed]   # an id a board file has is listed once
    order = {"verified": 0, "experimental": 1}
    return sorted(entries, key=lambda entry: (entry["status"] == "unsupported", order[entry["tier"]],
                                              entry["maker"].lower(), entry["name"].lower())), lines


def package_root(pkg):
    """A lumilang-tools package's directory, refused when neither node_modules nor the submodule holds it."""
    for d in (ROOT / "node_modules" / "@LumiLang" / pkg, ROOT / "lumilang-tools" / "packages" / pkg):
        if (d / "package.json").exists():
            return d
    raise SystemExit(f"@LumiLang/{pkg} is not installed and lumilang-tools is not checked out: "
                     "git submodule update --init lumilang-tools")
