#!/usr/bin/env python3
"""boardnvs - a board file's panel configuration as an NVS partition image.

    python3 tools/boardnvs.py <board-id> [-o nvs.bin] [--csv]

Writes the `panelcfg` namespace probe/main/handoff.c writes after a probe run,
from boards/<id>.yml, so a board flashed over USB with esptool boots the panel
image on its own pins (write it at the `nvs` offset, 0x9000). --csv prints the
nvs_partition_gen input instead. Exit 0 written, 2 refused.

@req HW-1 @req HW-23 @req HW-40 @req HW-46 @req HW-70 @req HW-83 @req HW-88
"""
import argparse
import csv
import io
import subprocess
import sys
from pathlib import Path

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
import boardgen  # noqa: E402

ROOT = boardgen.ROOT
NVS_SIZE = "0x6000"   # panel/partitions.csv
BUS = {"spi": 1, "i80": 2, "parallel": 2, "rgb": 3, "mipi_dsi": 4, "qspi": 5}   # panel.h panel_bus_t


def refuse_untimed(b):
    """The panel's bus, or a refusal: an rgb panel is driven by the timing it states, so one without is not written."""
    p = b.get("panel") or {}
    bus = p.get("interface")
    if bus not in BUS or (bus == "rgb" and not isinstance((p.get("timing") or {}).get("pclk_hz"), int)):
        raise SystemExit(f"{b['id']}: panel.interface {bus!r} carries no timing here - run the probe instead")
    return bus


def window_rows(panel):
    """@req HW-74: NVS `gapx`/`gapy` from panel.offset, as mksite's `gap=`."""
    offset = panel.get("offset")
    whole = isinstance(offset, list) and len(offset) == 2
    return [("gapx", "i32", int(offset[0])), ("gapy", "i32", int(offset[1]))] if whole else []


def rows(b):
    p, t = b.get("panel") or {}, b.get("touch") or {}
    pins, tpins = p.get("pins") or {}, t.get("pins") or {}
    bus = refuse_untimed(b)
    sig = [int(x) for x in boardgen.emit_pins(boardgen.BUS_PINS[bus], pins).split(", ")]
    sig += [boardgen.PIN_UNKNOWN] * (8 - len(sig))
    data, dw = boardgen.data_bus(pins)
    wiring, mount = boardgen.rotation_of(p)   # @req HW-70
    out = [("id", "string", b["id"]), ("ctrl", "string", boardgen.controller_of(p)),
           ("bus", "i32", BUS[bus]), ("w", "i32", p.get("width", 0)), ("h", "i32", p.get("height", 0)),
           ("dw", "i32", dw)]
    if boardgen.variant_of(p):   # HW-46: the tri-colour variant EPDVARIANT may select
        out += [("epdopt", "string", boardgen.variant_of(p)), ("epd", "string", "proven")]
    out += [(f"s{i}", "i32", v) for i, v in enumerate(sig)]
    out += [(f"d{i}", "i32", v) for i, v in enumerate(data)]
    flags = {"bl_low": pins.get("backlight_active") == "low", "swap_xy": wiring.get("swap_xy"),
             "mirror_x": wiring.get("mirror_x"), "mirror_y": wiring.get("mirror_y"),
             "bgr": p.get("rgb_order") == "bgr", "swap_bytes": False, "invert": p.get("invert")}
    out += [(k, "u8", 1 if v else 0) for k, v in flags.items()]
    out += [("rotm", "i32", mount), ("rot", "i32", mount)] + window_rows(p)
    if p.get("rotate_by"):   # @req HW-70: controller where a board's controller is known to turn, cpu where not
        if p["rotate_by"] not in ("auto", "controller", "cpu", "ppa"):
            raise SystemExit(f"{b['id']}: panel.rotate_by must be auto, controller, cpu or ppa, got {p['rotate_by']!r}")
        out += [("rotby", "string", p["rotate_by"])]
    width_millimetres, height_millimetres = boardgen.whole_millimetres(p)
    out += [("tsda", "i32", boardgen.pin(tpins.get("sda"))), ("tscl", "i32", boardgen.pin(tpins.get("scl"))),
            ("trst", "i32", max(-1, boardgen.pin(tpins.get("rst")))),
            ("tcs", "i32", max(-1, boardgen.pin(tpins.get("cs")))), ("tmiso", "i32", max(-1, boardgen.pin(tpins.get("miso")))),
            ("tctrl", "string", t.get("controller", "")),
            ("wmm", "i32", width_millimetres), ("hmm", "i32", height_millimetres),
            ("dmm", "i32", boardgen.mm(boardgen.diagonal_millimetres(b))), ("shape", "string", boardgen.shape_of(p.get("shape")))]
    out += gt911_rows(t, tpins, b)
    keys = boardgen.key_gpios(b)   # @req HW-42: role-set order, as panel_config.c reads k0..k5
    out += [(f"k{i}", "i32", max(-1, keys[i]) if i < len(keys) else -1) for i in range(6)]
    out += expander_rows(b) + battery_rows(b) + power_rows(b)
    return out + {"rgb": rgb_rows, "mipi_dsi": dsi_rows}.get(bus, lambda _: [])(p)


def dsi_rows(p):
    """@req HW-69. A DSI panel's DPI timing and link, as panel_config.c reads them; a board without them is refused."""
    t, link = p.get("timing") or {}, p.get("dsi") or {}
    ldo = link.get("dphy_ldo") or {}
    if not isinstance(t.get("pclk_hz"), int) or not isinstance(link.get("lanes"), int):
        raise SystemExit("a mipi_dsi panel states its timing and dsi.lanes - none here, so nothing is written")
    out = [(k, "i32", int(t.get(f, 0))) for k, f in (
        ("rpclk", "pclk_hz"), ("rhpw", "hsync_pulse_width"), ("rhbp", "hsync_back_porch"),
        ("rhfp", "hsync_front_porch"), ("rvpw", "vsync_pulse_width"), ("rvbp", "vsync_back_porch"),
        ("rvfp", "vsync_front_porch"))]
    return out + [("dln", "i32", link["lanes"]), ("dmbps", "i32", int(link.get("lane_mbps", 0))),
                  ("dldo", "i32", int(ldo.get("channel", 0))), ("dldomv", "i32", int(ldo.get("mv", 0)))]


def expander_rows(b):
    """@req HW-67 @req HW-88. The io_expander's keys and the coprocessor's pins, as panel_config.c's load_expander()
    reads them; none without either."""
    coprocessor = [(f"sdio{line}", "i32", pin) for line, pin in enumerate(boardgen.sdio_pins(b))]
    expander = boardgen.expander_of(b)
    if not expander:
        return coprocessor
    chip, addr, sda, scl, pins, low = expander
    return ([("exp", "string", chip), ("expa", "i32", addr), ("exsda", "i32", sda), ("exscl", "i32", scl)]
            + [(f"x{role}", "i32", pin) for role, pin in enumerate(pins)] + [("exlow", "i32", low)]
            + [("exup", "i32", boardgen.expander_pull_up(b["io_expander"])),
               ("exhold", "string", boardgen.expander_hold_text(b))] + coprocessor)


def battery_rows(board):
    """@req HW-132. `batt=` as the four ints panel_config.c reads (bat0..bat3); -1 throughout for a board with no sense line."""
    return [(f"bat{item}", "i32", value) for item, value in enumerate(boardgen.battery_fields(board) or [-1] * 4)]


def power_rows(board):
    """@req HW-83. `power_enable` as the string panel_config.c's load_power() reads; none without one."""
    power = boardgen.power_enable_text(board)
    return [("pwr", "string", power)] if power else []


def gt911_rows(touch, touch_pins, board):
    """@req HW-64. A GT911's INT and address, only beside its reset (a GPIO, or the io_expander's touch_reset,
    HW-67): the one case they select the address (tools/mksite.py's setup line says the same)."""
    reset = boardgen.pin(touch_pins.get("rst")) >= 0 or isinstance((board.get("io_expander") or {}).get("touch_reset"), int)
    paired = "GT911" in str(touch.get("controller", "")).upper() and reset and boardgen.pin(touch_pins.get("int")) >= 0
    return [("tirq", "i32", boardgen.pin(touch_pins.get("int")) if paired else -1),
            ("tadr", "i32", int(str(touch.get("addr") or 0), 0) if paired else 0)]


def rgb_rows(p):
    """The rgb timing, DMA guards and init bus, as panel_config.c's load_scan_timing() reads them
    and tools/nvsimage.js writes them from a setup line. Idle state is the opposite of active. @req HW-40"""
    t, spi = p.get("timing") or {}, (p.get("pins") or {}).get("init_spi") or {}
    out = [(k, "i32", int(t.get(f, 0))) for k, f in (
        ("rpclk", "pclk_hz"), ("rhpw", "hsync_pulse"), ("rhbp", "hsync_back"), ("rhfp", "hsync_front"),
        ("rvpw", "vsync_pulse"), ("rvbp", "vsync_back"), ("rvfp", "vsync_front"))]
    out += [("rhsl", "u8", 0 if t.get("hsync_active_low") else 1), ("rvsl", "u8", 0 if t.get("vsync_active_low") else 1),
            ("rdeh", "u8", 0), ("rpn", "u8", 1 if t.get("pclk_active_neg") else 0)]
    out += [(k, "i32", boardgen.pin(spi.get(f)) if isinstance(spi, dict) else -1)
            for k, f in (("ics", "cs"), ("isck", "sck"), ("isda", "mosi"))]
    return out + [("rrst", "u8", 1 if t.get("dma_restart_vsync") else 0), ("rbb", "i32", int(t.get("bounce_lines") or 0))]


def to_csv(b):
    f = io.StringIO()
    w = csv.writer(f, lineterminator="\n")
    w.writerow(["key", "type", "encoding", "value"])
    w.writerow(["panelcfg", "namespace", "", ""])
    for k, enc, v in rows(b):
        w.writerow([k, "data", enc, v])
    return f.getvalue()


def main():
    ap = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    ap.add_argument("board")
    ap.add_argument("-o", "--out", default=None)
    ap.add_argument("--csv", action="store_true")
    a = ap.parse_args()
    path = ROOT / "boards" / f"{a.board}.yml"
    if not path.exists():
        print(f"boardnvs: no {path.relative_to(ROOT)}", file=sys.stderr)
        return 2
    text = to_csv(yaml.safe_load(path.read_text()))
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
