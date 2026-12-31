#!/usr/bin/env python3
# @req HW-41
"""Imported boards against the tools that consume board files.

    python3 tools/test_board_import.py

@lumilang/board-import (lumilang-tools) keeps its own copy of
probe/main/logic.c's pl_pin_reserved, because a package cannot reach into
main; this compiles logic.c and holds the copy to it. Its list of display and
touch drivers is held to this checkout's sources the same way. Then every fixture the
package ships is imported and put through what a board file meets here: the
per-board checks of tools/test_boards.py, boardgen, boardnvs, the flashing
page's own reader and setup line, and logic.c itself on every pin it names.
Where a board on file is also described in another format, the import must
land on the board file's pins, and every value the sources disagree on is
listed below, so a new disagreement or a fixed one both fail. Needs cc, node
and the root `npm ci`. Exit 0 clean, 1 on a finding.
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import boardgen  # noqa: E402
import boardnvs  # noqa: E402
import firmware_headers  # noqa: E402
import boardsite  # noqa: E402
import test_boards  # noqa: E402

CHIPS_C = [("ESP32", "PL_CHIP_ESP32", 0), ("ESP32", "PL_CHIP_ESP32", 2), ("ESP32", "PL_CHIP_ESP32", 4),
           ("ESP32-S2", "PL_CHIP_S2_S3", 0), ("ESP32-S3", "PL_CHIP_S3", 0), ("ESP32-P4", "PL_CHIP_P4", 0)]

S3 = {"chip": "ESP32-S3", "uartConsole": True}
# fixture, import options, the board on file it describes (or None), and every field both state and disagree
# on, as {board path: (imported, on file)}. A field only one side states is not compared.
CASES = [
    ("esphome/guition-4848s040.yaml", S3, "esp32-4848s040c",
     {"panel.timing.pclk_hz": (12000000, 12500000), "panel.timing.hsync_back": (20, 50),
      "panel.timing.vsync_back": (10, 20), "panel.controller": ("ST7701S", "ST7701")}),
    ("openhasp/esp32-s3-4848S040.ini", S3, "esp32-4848s040c",
     {"panel.timing.pclk_hz": (12000000, 12500000), "panel.timing.pclk_active_neg": (True, False)}),
    ("platformio/esp32-4848S040CIY1.json", S3, "esp32-4848s040c", {}),
    ("tasmota/ESP32S3-4848S040_display.ini", S3, "esp32-4848s040c", {"panel.timing.pclk_hz": (6000000, 12500000)}),
    ("platformio/esp32-2424S012C.json", {}, "esp32-2424s012",
     {"panel.timing.freq_write_hz": (80000000, 40000000)}),
    ("esphome/m5stack-dial.yaml", {}, "m5dial", {"touch.controller": ("FT5x06", "FT3267")}),
    ("tasmota/M5Stack_Dial_display.ini", {"chip": "ESP32-S3"}, "m5dial",
     {"touch.pins.int": ("none", 14), "panel.invert": (False, True)}),   # its placeholder init sends no INVON: Tasmota's default
    ("openhasp/esp32-terminal.ini", {"env": "esp32-terminal-rgb_16MB"}, "dlc35010r",
     {"panel.width": (320, 480), "panel.height": (480, 320), "touch.controller": ("FT6336", "FT6236/FT5x06")}),
    ("tasmota/Elecrow_Terminal_ILI9488_p16_display.ini", {"chip": "ESP32-S3"}, "dlc35010r",
     {"panel.timing.freq_write_hz": (20000000, 80000000), "touch.controller": ("FT5x06", "FT6236/FT5x06")}),
    ("esphome/cyd-2432s028r.yaml", {}, None, {}),
    ("openhasp/esp32-2432s028.ini", {}, None, {}),
    ("tft_espi/cyd-User_Setup.h", {"chip": "ESP32"}, None, {}),
    ("lovyangfx/cyd-LovyanGFX_CYD_Settings.h", {}, None, {}),
    ("platformio/esp32-2432S028R.json", {}, None, {}),
]
# Compared on a round trip: what a source can state about wiring and the panel. Not relayed: ids, names, notes.
COMPARED = ("panel.width", "panel.height", "panel.interface", "panel.controller", "panel.invert", "panel.rgb_order",
            "panel.rotation.swap_xy", "panel.rotation.mirror_x", "panel.rotation.mirror_y", "panel.timing.",
            "panel.pins.", "touch.controller", "touch.addr", "touch.pins.")

fails = []


FP = ROOT / "components/board_fp"   # logic.c shares the fingerprint core (HW-34)


def check(ok, what):
    if not ok:
        fails.append(what)


def node(script):
    r = subprocess.run(["node", "--input-type=module", "-e", script], cwd=ROOT, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(f"test_board_import: node failed - npm ci at the root first?\n{r.stderr[-2000:]}")
    return json.loads(r.stdout)


def reserved_from_c():
    """pl_pin_reserved for every chip row and GPIO 0..63, from logic.c compiled here."""
    rows = "".join('{"%s/%d", %s, %d},' % (n, k, c, k) for n, c, k in CHIPS_C)
    src = ('#include <stdio.h>\n#include "logic.h"\nint main(void){struct{const char*n;pl_chip_t c;unsigned k;}r[]={%s};'
           'printf("{");for(unsigned i=0;i<sizeof r/sizeof r[0];i++){printf("%%s\\"%%s\\":[",i?",":"",r[i].n);'
           'int f=1;for(int g=0;g<64;g++)if(pl_pin_reserved(r[i].c,r[i].k,g)){printf("%%s%%d",f?"":",",g);f=0;}'
           'printf("]");}printf("}\\n");return 0;}\n') % rows
    firmware_headers.write(["probe"])
    with tempfile.TemporaryDirectory() as d:
        c, exe = Path(d) / "dump.c", Path(d) / "dump"
        c.write_text(src)
        cc = subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-o", str(exe), str(c),
                             str(ROOT / "probe/main/logic.c"), str(FP / "bfp_core.c"), "-I", str(ROOT / "probe/main"),
                             "-I", str(FP / "include"), "-I", str(ROOT / "components/board_io/include")], capture_output=True, text=True)
        if cc.returncode:
            raise SystemExit(f"test_board_import: logic.c did not compile\n{cc.stderr[-2000:]}")
        return json.loads(subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout)


def flat(d, base=""):
    out = {}
    for k, v in (d or {}).items():
        p = f"{base}.{k}" if base else k
        if isinstance(v, dict):
            out.update(flat(v, p))
        else:
            out[p] = v
    return out


def compared(path):
    return any(path == c or (c.endswith(".") and path.startswith(c)) for c in COMPARED)


def check_tools(f, b, text):
    """The board tools and the page take the imported board."""
    p = b["panel"]
    bus, pins = p["interface"], p.get("pins") or {}
    try:
        boardgen.emit_pins(boardgen.BUS_PINS[bus], pins)
        boardgen.data_bus(pins)
        boardgen.init_spi(pins)
        if bus != "rgb":
            boardnvs.rows(b)
    except (SystemExit, Exception) as e:  # noqa: BLE001 - any refusal is the finding
        check(False, f"{f}: boardgen/boardnvs refuse it: {e}")
    line = boardsite.board_setup(boardsite.read_board_text(text), unverified_ok=True)
    check(line is not None and line.startswith(f"id={b['id']} ") and " sig=" in line,
          f"{f}: the page makes no setup line from it: {line!r}")


def check_reserved(f, b, opts, c_table):
    """Every GPIO it names, against logic.c itself for the board's chip."""
    pins = b["panel"].get("pins") or {}
    chip = (b.get("mcu") or {}).get("chip")
    reserved = set(c_table.get(f"{chip}/0", []))
    for path, v in flat({"panel": pins, "touch": (b.get("touch") or {}).get("pins")}).items():
        for g in (v if isinstance(v, list) else [v]):
            if not isinstance(g, int) or g not in reserved:
                continue
            usb = chip in ("ESP32-S2", "ESP32-S3") and g in (19, 20) and opts.get("uartConsole")
            inp = chip == "ESP32" and 34 <= g <= 39 and path.split(".")[-1] in ("miso", "busy", "int")
            check(usb or inp, f"{f}: {path} drives GPIO {g}, which logic.c reserves on {chip}")


def check_on_file(f, b, on_file, want_diff):
    """Where a board file exists, the import agrees with it except where the fixture says."""
    ref = yaml.safe_load((ROOT / "boards" / f"{on_file}.yml").read_text())
    mine = {k: v for k, v in flat(b).items() if compared(k) and v not in ("unknown",)}
    theirs = {k: v for k, v in flat(ref).items() if compared(k)}
    diff = {}
    for k in sorted(set(mine) | set(theirs)):
        a, z = mine.get(k), theirs.get(k)
        same_text = isinstance(a, str) and isinstance(z, str) and a.upper() == z.upper()
        if k in mine and k in theirs and a != z and not same_text:
            diff[k] = (a, z)
    check(diff == {k: tuple(v) for k, v in want_diff.items()},
          f"{f} against boards/{on_file}.yml: disagrees on {diff}, expected {want_diff}")


def main():
    c_table = reserved_from_c()
    js_table = node('const m = await import("@lumilang/board-import"); console.log(JSON.stringify(m.reservedTable()));')
    js_flat = {f"{chip}/{pkg}": pins for chip, by in js_table.items() for pkg, pins in by.items()}
    check(js_flat == c_table, f"the package's reserved pins differ from logic.c's: package {js_flat}, logic.c {c_table}")

    # The package's list of the panel's display and touch drivers, against this checkout's sources.
    drivers = subprocess.run(["node", "lumilang-tools/packages/board-import/scripts/drivers.mjs", ".", "--check"], cwd=ROOT, capture_output=True, text=True)
    check(drivers.returncode == 0, f"the importer's driver list: {drivers.stderr[-600:].strip()}")

    cases = json.dumps([[f, o] for f, o, _, _ in CASES])
    results = node(
        'import { readFileSync } from "node:fs";'
        'const m = await import("@lumilang/board-import");'
        f'const cases = {cases};'
        'const out = cases.map(([f, o]) => { const t = readFileSync(new URL(import.meta.resolve(`@lumilang/board-import/fixtures/${f}`)), "utf8");'
        ' const r = m.importBoard(t, o); return { r, yaml: r.board ? m.toBoardYaml(r.board) : null }; });'
        'console.log(JSON.stringify(out));')

    for (f, opts, on_file, want_diff), got in zip(CASES, results):
        r, text = got["r"], got["yaml"]
        b = r["board"]
        check(r["ok"], f"{f}: import not ok: {[e['message'] for e in r['errors']]}")
        if not b:
            continue
        # The YAML the page and the CLI write reads back, under PyYAML's 1.1 rules, as the same board.
        check(yaml.safe_load(text) == b, f"{f}: its YAML does not read back as the board")
        test_boards.check_board_physics(b)
        test_boards.check_init_bus(b)
        check_tools(f, b, text)
        check_reserved(f, b, opts, c_table)
        if on_file:
            check_on_file(f, b, on_file, want_diff)

    if fails:
        print(f"{len(fails)} problem(s):")
        for x in fails:
            print("  -", x)
        return 1
    print(f"board import ok - reserved pins match logic.c on {len(c_table)} chip rows; "
          f"{len(CASES)} fixtures import, {sum(1 for c in CASES if c[2])} against a board on file")
    return 0


if __name__ == "__main__":
    test_boards.fails = fails
    sys.exit(main())
