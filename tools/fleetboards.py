#!/usr/bin/env python3
"""Every board in boards/*.yml as the renderer and lumilangcheck see it: its screen, density, shape, pixels, LVGL pool,
LumiLang heap and size classes, and the manifest a document is checked against on it.

    python3 tools/fleetboards.py            one line per board
    python3 tools/fleetboards.py --json     the same as JSON

The screen is the board's own (`panel.width` x `panel.height`, turned by `panel.rotation_shown`, else `panel.rotation`),
not TOUCH.md section 13's design geometries; the density is panel_dpi()'s (whole-millimetre glass, else the diagonal,
else 150); the pool is CONFIG_PANEL_LVGL_POOL_SIZE in the sdkconfig fragments the board's image class builds with (plugc's
sdk_selection()), or INTERNAL_POOL_BYTES when the class is the PSRAM tier and the board has none (lv_pool_alloc.c,
HW-32); the heap is the room for one document above LUMINODE_HEAP_RESERVE: the board's PSRAM less that reserve, else the
class's `document_heap` in plugin/targets.json; the classes are SPEC's (round; compact under 42 mm on the short side;
wide past 100 mm on the long side; portrait or landscape), as lumilang-mcp's boardClasses() and the panel derive them. An
e-paper board draws LVGL I1 and reads as `mono`.
"""
import argparse
import functools
import json
import re
import sys
from pathlib import Path

import yaml

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
import boardgen  # noqa: E402

PANEL_DPI_DEFAULT = 150
MANIFEST = ROOT / "lumilang" / "manifest.example.json"
POOL_SETTING = "CONFIG_PANEL_LVGL_POOL_SIZE"   # panel/main/lvhook/Kconfig.pool


@functools.cache
def targets():
    return json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]


@functools.cache
def internal_pool():
    """INTERNAL_POOL_BYTES: the pool a PSRAM-tier image takes from internal RAM when no PSRAM boots (lv_pool_alloc.c)."""
    text = (ROOT / "panel" / "main" / "lvhook" / "lv_pool_alloc.c").read_text()
    return int(re.search(r"^#define INTERNAL_POOL_BYTES (\d+)", text, re.M).group(1))


@functools.cache
def heap_reserve():
    """LUMINODE_HEAP_RESERVE: what LumiLang's heap leaves free under any document (luminode.h)."""
    text = (ROOT / "lumilang" / "include" / "luminode.h").read_text()
    return int(re.search(r"^#define LUMINODE_HEAP_RESERVE (\d+)u", text, re.M).group(1))


def heap_of(image_class, psram):
    """The LumiLang heap one document may hold: the PSRAM less the reserve, else the class's recorded internal room."""
    target = targets()[image_class]
    if psram and target.get("psram_bytes"):
        return target["psram_bytes"] - heap_reserve()
    if "document_heap" not in target:
        raise SystemExit(f"fleetboards: plugin/targets.json gives {image_class} no document_heap for a board without PSRAM")
    return target["document_heap"]["bytes"]


@functools.cache
def pool_of_class(image_class):
    """CONFIG_PANEL_LVGL_POOL_SIZE as the class's image is configured: the last fragment that sets it wins."""
    target = targets()[image_class]
    fragments = ["sdkconfig.defaults", *target.get("fragments", [])] if target.get("fragments") else \
        ["sdkconfig.defaults", f"sdkconfig.defaults.{target['chip']}"]
    pool = None
    for fragment in fragments:
        path = ROOT / "panel" / fragment
        if path.exists():
            hit = re.findall(rf"^{POOL_SETTING}=(\d+)$", path.read_text(), re.M)
            pool = int(hit[-1]) if hit else pool
    if pool is None:
        raise SystemExit(f"fleetboards: no {POOL_SETTING} in {fragments} for {image_class}")
    return pool


def dpi_of(board):
    """panel_dpi(): the whole-millimetre glass's diagonal, else boardgen.diagonal_millimetres(), else 150."""
    panel = board["panel"]
    width_millimetres, height_millimetres = boardgen.whole_millimetres(panel)
    diagonal = ((width_millimetres ** 2 + height_millimetres ** 2) ** 0.5 if width_millimetres and height_millimetres
                else float(boardgen.diagonal_millimetres(board) or 0))
    if diagonal <= 0:
        return PANEL_DPI_DEFAULT
    return int((panel["width"] ** 2 + panel["height"] ** 2) ** 0.5 / (diagonal / 25.4) + 0.5)


def classes_of(width, height, dpi, shape):
    short, long = min(width, height) * 25.4 / dpi, max(width, height) * 25.4 / dpi   # millimetres
    return ((["round"] if shape == "round" else []) + ["compact" if short < 42 else "regular"]
            + (["wide"] if long > 100 else []) + ["portrait" if height > width else "landscape"])


def profile(board):
    panel = board["panel"]
    _, mount, shown = boardgen.rotation_of(panel)
    degrees = mount if shown is None else shown
    width, height = (panel["height"], panel["width"]) if degrees in (90, 270) else (panel["width"], panel["height"])
    shape = panel.get("shape", "rect")
    dpi = dpi_of(board)
    epaper = panel.get("tech") == "epaper"
    image_class = board["mcu"]["image_class"]
    psram = board["mcu"].get("psram_mb") not in (None, "none", 0)
    pool = pool_of_class(image_class)
    if targets()[image_class].get("psram_bytes") and not psram:   # a PSRAM-tier image on a board with none
        pool = min(pool, internal_pool())
    return {"id": board["id"], "w": width, "h": height, "dpi": dpi, "shape": shape, "chip": board["mcu"]["chip"],
            "image_class": image_class, "psram": psram,
            "pool": pool, "heap": heap_of(image_class, psram), "epaper": epaper, "color": "i1" if epaper else None,
            "display": "mono" if epaper else "colour", "classes": classes_of(width, height, dpi, shape)}


@functools.cache
def _profiles():
    out = []
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text())
        if isinstance(board, dict) and board.get("id") and board.get("panel") and board.get("mcu"):
            out.append(profile(board))
    return tuple(json.dumps(board, sort_keys=True) for board in out)


def profiles():
    """One dict per board in boards/*.yml, sorted by id; a fresh copy each call."""
    return [json.loads(board) for board in _profiles()]


def manifest(board):
    """The example device's capabilities on this board's screen, as lumilang-mcp's manifestFor() and lumilang_deploy build it,
    with the board's display kind."""
    capabilities = json.loads(MANIFEST.read_text())
    capabilities.pop("device", None)
    capabilities["panel"] = {"w": board["w"], "h": board["h"], "dpi": board["dpi"], "shape": board["shape"]}
    capabilities["classes"] = board["classes"]
    capabilities["display"] = board["display"]
    # An esp32c3 image is built at PANEL_FILL 1 (lumilang/ports/esp-idf/lumilang/CMakeLists.txt): ramps, no mark, and its
    # announce leaves `fill_pattern` out, so lumilangcheck refuses a pattern for it here as the device would (UI-134).
    if board["chip"].lower().replace("-", "") == "esp32c3":   # boards/*.yml writes ESP32-C3
        capabilities["features"] = [feature for feature in capabilities["features"] if feature != "fill_pattern"]
    # An image class built at PANEL_SHADOW 0 (plugin/targets.json `defines`) announces no `shadow` and refuses one (UI-137).
    if not shadows_drawn(board["image_class"]):
        capabilities["features"] = [feature for feature in capabilities["features"] if feature != "shadow"]
    return capabilities


def shadows_drawn(image_class):
    """Whether this image class's image is built with shadows: lumilang/ports/esp-idf's PANEL_SHADOW, 1 unless its defines say 0."""
    return bool((targets()[image_class].get("defines") or {}).get("PANEL_SHADOW", 1))


def harness_args(board):
    """render_harness's arguments for this board's screen, pixels, LVGL pool and LumiLang heap."""
    args = ["--size", f"{board['w']}x{board['h']}", "--dpi", str(board["dpi"]), "--shape", board["shape"],
            "--pool", str(board["pool"]), "--heap", str(board["heap"])]
    # A board with no PSRAM keeps no `cache` copy (UI-94), so none takes its heap.
    return args + ([] if board["psram"] else ["--psram-free", "0"]) + (["--color", board["color"]] if board["color"] else [])


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--json", action="store_true", help="every board's profile as JSON")
    arguments = parser.parse_args()
    boards = profiles()
    if arguments.json:
        print(json.dumps(boards, indent=1))
        return 0
    for board in boards:
        print(f"{board['id']:32} {board['w']:>4}x{board['h']:<4} {board['dpi']:>3} dpi {board['shape']:5} "
              f"{board['chip']:9} {board['image_class']:16} pool {board['pool']:>6} heap {board['heap']:>8} {board['display']:6} "
              f"{','.join(board['classes'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
