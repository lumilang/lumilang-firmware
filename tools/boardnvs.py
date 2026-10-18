#!/usr/bin/env python3
"""boardnvs - a board file's panel configuration as an NVS partition image.

    python3 tools/boardnvs.py <board-id> [-o nvs.bin] [--csv | --line]
    python3 tools/boardnvs.py --sync-js | --check-js

Writes the `panelcfg` namespace probe/main/handoff.c writes after a probe run,
from boards/<id>.yml, so a board flashed over USB with esptool boots the panel
image on its own pins (write it at the `nvs` offset, 0x9000). The board becomes
a setup line through lumilang-tools' composer, and the NVS keys come from that
line by the `nvs` column of setup_fields.json, so the image carries what the
panel parses. --csv prints the nvs_partition_gen input instead; --line prints
the sealed `setup` line for a terminal. --sync-js rewrites the schema block of
tools/nvsimage.js, --check-js fails when it is stale. Exit 0 written, 2 refused.

@req HW-1 @req HW-23 @req HW-40 @req HW-46 @req HW-70 @req HW-83 @req HW-88 @req HW-149
"""
import argparse
import csv
import io
import json
import re
import subprocess
import sys
from pathlib import Path

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
import boardgen  # noqa: E402

ROOT = boardgen.ROOT
sys.path.insert(0, str(ROOT / "lumilang-tools" / "packages" / "board-fingerprint" / "python"))
import board_setup  # noqa: E402

NVS_SIZE = "0x6000"   # panel/partitions.csv
LINE_BUS = {"spi": "spi", "i80": "i80", "parallel": "i80", "rgb": "rgb", "mipi_dsi": "dsi", "qspi": "qspi"}
PANEL_BUS = {"spi": 1, "i80": 2, "rgb": 3, "dsi": 4, "qspi": 5}   # panel.h panel_bus_t
JS_PATH = ROOT / "tools" / "nvsimage.js"
JS_BLOCK = re.compile(r"(// BEGIN setup_fields.*?\n)(.*?)(// END setup_fields\n)", re.S)
JS_ROW_KEYS = ("key", "kind", "count", "size", "words", "range", "default", "default_from", "nvs")


def refuse_untimed(board):
    """The panel's bus, or a refusal: an rgb panel is driven by the timing it states, so one without is not written."""
    panel = board.get("panel") or {}
    bus = panel.get("interface")
    if bus not in LINE_BUS or (bus == "rgb" and not isinstance((panel.get("timing") or {}).get("pclk_hz"), int)):
        raise SystemExit(f"{board['id']}: panel.interface {bus!r} carries no timing here - run the probe instead")
    return bus


def pins_of(names, source):
    """GPIOs of `names` in `source`; an unwired or unknown pin is -1, as the line states it."""
    return [max(-1, boardgen.pin(source.get(name))) for name in names]


def flag(on):
    return 1 if on else None


def rgb_fields(panel):
    """@req HW-40. The rgb timing as `rgb=` (eight items; the last holds the idle and edge bits), the DMA guards and the init bus."""
    timing = panel.get("timing") or {}
    names = ("pclk_hz", "hsync_pulse", "hsync_back", "hsync_front", "vsync_pulse", "vsync_back", "vsync_front")
    flags = ((0 if timing.get("hsync_active_low") else 1) | (0 if timing.get("vsync_active_low") else 2)
             | (8 if timing.get("pclk_active_neg") else 0))
    init = (panel.get("pins") or {}).get("init_spi")
    return {"rgb": [int(timing.get(name, 0)) for name in names] + [flags],
            "rgbrst": flag(timing.get("dma_restart_vsync")), "bb": int(timing.get("bounce_lines") or 0) or None,
            "ispi": pins_of(("cs", "sck", "mosi"), init) if isinstance(init, dict) else None}


def dsi_fields(panel):
    """@req HW-69. A DSI panel's DPI timing as `rgb=` and its link as `dsi=`; a panel without them is refused."""
    timing, link = panel.get("timing") or {}, panel.get("dsi") or {}
    ldo = link.get("dphy_ldo") or {}
    if not isinstance(timing.get("pclk_hz"), int) or not isinstance(link.get("lanes"), int):
        raise SystemExit("a mipi_dsi panel states its timing and dsi.lanes - none here, so nothing is written")
    names = ("pclk_hz", "hsync_pulse_width", "hsync_back_porch", "hsync_front_porch",
             "vsync_pulse_width", "vsync_back_porch", "vsync_front_porch")
    return {"rgb": [int(timing.get(name, 0)) for name in names] + [0],
            "dsi": [link["lanes"], int(link.get("lane_mbps", 0)), int(ldo.get("channel", 0)), int(ldo.get("mv", 0))]}


def expander_fields(board):
    """@req HW-67. The io_expander's keys; none without one."""
    expander = boardgen.expander_of(board)
    if not expander:
        return {}
    chip, address, sda, scl, pins, low = expander
    return {"exp": chip, "expa": address, "expbus": [sda, scl], "expio": pins, "explow": low,
            "expup": boardgen.expander_pull_up(board["io_expander"]) or None, "exhold": boardgen.expander_hold_text(board) or None}


def gt911_rows(touch, touch_pins, board):
    """@req HW-64. A GT911's INT and address, only beside its reset (a GPIO, or the io_expander's touch_reset, HW-67): the
    one case they select the address."""
    reset = boardgen.pin(touch_pins.get("rst")) >= 0 or isinstance((board.get("io_expander") or {}).get("touch_reset"), int)
    paired = "GT911" in str(touch.get("controller", "")).upper() and reset and boardgen.pin(touch_pins.get("int")) >= 0
    return [("tirq", "i32", boardgen.pin(touch_pins.get("int")) if paired else -1),
            ("tadr", "i32", int(str(touch.get("addr") or 0), 0) if paired else 0)]


def touch_fields(board):
    """The touch bus, controller and, for a GT911, its INT and address."""
    touch = board.get("touch") or {}
    pins = touch.get("pins") or {}
    wired = dict(zip(("tsda", "tscl", "trst", "tcs", "tmiso"), pins_of(("sda", "scl", "rst", "cs", "miso"), pins)))
    interrupt = {key: value for key, _, value in gt911_rows(touch, pins, board)}
    return {**{key: pin if pin >= 0 else None for key, pin in wired.items()}, "tctrl": touch.get("controller") or None,
            "tirq": interrupt["tirq"] if interrupt["tirq"] >= 0 else None, "tadr": interrupt["tadr"] or None}


def panel_fields(board, bus):
    """The panel's identity, wiring, orientation and window."""
    panel = board.get("panel") or {}
    pins = panel.get("pins") or {}
    wiring, mount = boardgen.rotation_of(panel)
    data, data_width = boardgen.data_bus(pins)
    signals = pins_of(boardgen.BUS_PINS[bus], pins)
    while len(signals) > board_setup.SETUP_FIELDS["sig"]["min"][LINE_BUS[bus]] and signals[-1] < 0:
        signals.pop()
    offset = panel.get("offset")
    return {"id": board["id"], "ctrl": boardgen.controller_of(panel), "bus": LINE_BUS[bus],
            "w": panel.get("width", 0), "h": panel.get("height", 0), "dw": data_width or None, "sig": signals,
            "data": data[:data_width] or None,
            "bl_low": flag(pins.get("backlight_active") == "low"), "swap_xy": flag(wiring.get("swap_xy")),
            "mirror_x": flag(wiring.get("mirror_x")), "mirror_y": flag(wiring.get("mirror_y")),
            "bgr": flag(panel.get("rgb_order") == "bgr"), "invert": flag(panel.get("invert")),
            "rotm": mount or None, "rotby": panel.get("rotate_by") or None,   # @req HW-70: rot is rotm when not stated
            "shape": boardgen.shape_of(panel.get("shape")) or None,
            "gap": [int(offset[0]), int(offset[1])] if isinstance(offset, list) and len(offset) == 2 else None}   # @req HW-74


def size_fields(board):
    """@req HW-11. The active area, else the diagonal; `dmm` is the composer's whenever the area is stated."""
    panel = board.get("panel") or {}
    width, height = boardgen.whole_millimetres(panel)
    aspect = boardgen.pixel_aspect(panel)
    return {"wmm": width or None, "hmm": height or None,
            "dmm": None if width else boardgen.mm(boardgen.diagonal_millimetres(board)) or None,
            "pxa": aspect if aspect not in (None, 1000) else None}


def board_fields(board):
    """What the board file states beyond the panel: keys, the coprocessor, the cell, power enables and an e-paper variant."""
    variant = boardgen.variant_of(board.get("panel") or {})   # @req HW-46: the tri-colour variant EPDVARIANT may select
    keys = [max(-1, key) for key in boardgen.key_gpios(board)]   # @req HW-42: role-set order
    return {"keys": keys or None, "sdio": boardgen.sdio_pins(board) or None, "batt": boardgen.battery_fields(board),   # @req HW-88 @req HW-132
            "pwr": boardgen.power_enable_text(board) or None, "epdopt": variant or None, "epd": "proven" if variant else None}


def setup_fields(board):
    """The board file as setup-line fields, keyed as the schema keys them. A key the board does not state is left out,
    so the schema's default stands; the composer judges the whole."""
    bus = refuse_untimed(board)
    scan = {"rgb": rgb_fields, "mipi_dsi": dsi_fields}.get(bus, lambda _: {})(board.get("panel") or {})
    return {**panel_fields(board, bus), **size_fields(board), **board_fields(board), **scan,
            **expander_fields(board), **touch_fields(board)}


def compose(board):
    """The composer's verdict on the board file: {line, lacks}, or a refusal naming each field it found wrong."""
    result = board_setup.compose_line(setup_fields(board))
    if not result["ok"]:
        raise SystemExit(f"{board['id']}: the setup line is refused: {', '.join(result['errors'])}")
    return result


def to_number(text):
    return int(text, 16) if "x" in text else int(text, 10)


def default_of(row, fields):
    """A field's text when the line omits it: its `default_from` field's text, else its own default."""
    if "default_from" in row:
        source = board_setup.SETUP_FIELDS[row["default_from"]]
        return fields[source["key"]] if source["key"] in fields else default_of(source, fields)
    return row["default"]


def field_rows(row, fields):
    """The NVS rows (key, type, value) of one schema row, from the line's fields; a stored key is always written."""
    text = fields[row["key"]] if row["key"] in fields else default_of(row, fields)
    names, kind = row["nvs"], row["kind"]
    if kind == "bool":
        return [(names[0], "u8", int(text == "1"))]
    if kind == "bus":
        return [(names[0], "i32", PANEL_BUS[text])]
    if kind in ("int", "byte", "aspect", "rot"):
        return [(names[0], "i32", to_number(text))]
    if kind in ("list", "fit"):
        given, fill = text.split(","), row["default"].split(",")
        return [(name, "i32", to_number(given[item] if item < len(given) else fill[item])) for item, name in enumerate(names)]
    if kind == "rgb":   # the first seven items are timings, the last holds the four bits the last four keys take
        items = [to_number(item) for item in text.split(",")]
        return ([(name, "i32", items[item]) for item, name in enumerate(names[:7])]
                + [(name, "u8", items[7] >> bit & 1) for bit, name in enumerate(names[7:])])
    return [(names[0], "string", text)]


def line_rows(line):
    """The NVS rows a composed line stores, in the schema's order; the e-paper keys only for a board that states a variant, pwr only where one is stated."""
    parsed = board_setup.parse_line(line)
    if not parsed["ok"]:
        raise SystemExit(f"the setup line is refused: {', '.join(parsed['errors'])}")
    fields = parsed["fields"]
    return [each for row in board_setup.SCHEMA["fields"] if row["nvs"] and (fields.get("epdopt") or row["key"] not in ("epd", "epdopt")) and (fields.get("pwr") or row["key"] != "pwr")
            for each in field_rows(row, fields)]


def rows(board):
    return line_rows(compose(board)["line"])


def sealed_line(line):
    """What a terminal takes: the verb, then the line led by its byte count."""
    return board_setup.SCHEMA["verb"] + board_setup.seal_line(line)


def js_block():
    """The schema block nvsimage.js carries: the page inlines that file, so it cannot read the JSON itself."""
    lines = [json.dumps({key: row[key] for key in JS_ROW_KEYS if key in row}, separators=(",", ":"))
             for row in board_setup.SCHEMA["fields"]]
    return "const SETUP_NVS = JSON.parse(`[\n" + ",\n".join(lines) + "]`);\n"


def sync_js(write):
    """True when nvsimage.js carries the schema's block; with `write`, makes it so."""
    text = JS_PATH.read_text()
    fresh = JS_BLOCK.sub(lambda found: found.group(1) + js_block() + found.group(3), text)
    if write and fresh != text:
        JS_PATH.write_text(fresh)
    return fresh == text


def to_csv(table):
    f = io.StringIO()
    w = csv.writer(f, lineterminator="\n")
    w.writerow(["key", "type", "encoding", "value"])
    w.writerow(["panelcfg", "namespace", "", ""])
    for key, encoding, value in table:
        w.writerow([key, "data", encoding, value])
    return f.getvalue()


def main():
    ap = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    ap.add_argument("board", nargs="?")
    ap.add_argument("-o", "--out", default=None)
    ap.add_argument("--csv", action="store_true")
    ap.add_argument("--line", action="store_true", help="print the sealed setup line instead")
    ap.add_argument("--sync-js", action="store_true", help="rewrite the schema block of tools/nvsimage.js")
    ap.add_argument("--check-js", action="store_true", help="exit 1 when that block is stale")
    a = ap.parse_args()
    if a.sync_js or a.check_js:
        stale = not sync_js(write=a.sync_js)
        print("boardnvs: tools/nvsimage.js's schema block is " + ("stale - run --sync-js" if stale and a.check_js else "current"))
        return 1 if stale and a.check_js else 0
    path = ROOT / "boards" / f"{a.board}.yml"
    if not a.board or not path.exists():
        print(f"boardnvs: no board file {a.board!r} under boards/", file=sys.stderr)
        return 2
    result = compose(yaml.safe_load(path.read_text()))
    for lack in result["lacks"]:
        print(f"boardnvs: {a.board} lacks {lack['field']}: {lack['why']}", file=sys.stderr)
    if a.line:
        print(sealed_line(result["line"]))
        return 0
    text = to_csv(line_rows(result["line"]))
    if a.csv:
        print(text, end="")
        return 0
    out = Path(a.out or f"nvs-{a.board}.bin")
    src = out.with_suffix(".csv")
    src.write_text(text)
    r = subprocess.run([sys.executable, "-m", "esp_idf_nvs_partition_gen", "generate", str(src), str(out), NVS_SIZE])
    if r.returncode:
        print("boardnvs: nvs_partition_gen failed - run with the ESP-IDF python (esp-idf-nvs-partition-gen)",
              file=sys.stderr)
        return 2
    print(f"wrote {out} - write it at 0x9000 after the panel image")
    return 0


if __name__ == "__main__":
    sys.exit(main())
