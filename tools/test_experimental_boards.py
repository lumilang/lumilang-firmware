#!/usr/bin/env python3
"""
@req HW-74

tools/experimental_boards.py: the files it writes are a pure function of the catalogue, the same physical board is one
file from the best source, a hand-written file is never touched, and every file gives a setup line the page can send.

    python3 tools/test_experimental_boards.py
"""
import json
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import experimental_boards as generator  # noqa: E402
import mksite  # noqa: E402

failures = []


def check(what, ok, detail=""):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}" + (f"  - {detail}" if detail and not ok else ""))
    if not ok:
        failures.append(what)


def entry(ident, source, **over):
    base = {"id": ident, "vendor": "Acme", "mcu": "ESP32-S3", "source": source,
            "panel": {"width": 240, "height": 320, "bus": "spi", "controller": "ST7789"},
            "pins": {"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 7}}
    base.update(over)
    return base


def tree(root, entries, hand=None):
    (root / "boards" / "reference").mkdir(parents=True)
    (root / "boards" / "reference" / "esp32-display-pinmaps.yaml").write_text(json.dumps({"boards": entries}))
    for name, text in (hand or {}).items():
        (root / "boards" / name).write_text(text)
    (root / "panel" / "main").mkdir(parents=True)
    shutil.copy(ROOT / "panel" / "main" / "setup_pins.h", root / "panel" / "main" / "setup_pins.h")


def test_one_physical_board_is_one_file_from_the_best_source():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("acme_tft", "https://github.com/Bodmer/TFT_eSPI/blob/x/Setup1.h"),
                    entry("acme_lovyan", "https://github.com/lovyan03/LovyanGFX/blob/x/all.hpp", aliases=["ACME2432"]),
                    entry("acme_other", "https://example.org/x", aliases=["ACME2432"],
                          pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 6})])
        offered, _ = generator.plan(mksite.PANEL_DRIVES, root)
        check("three listings are one board", len(offered) == 1, list(offered))
        board = next(iter(offered.values()))
        check("from LovyanGFX before TFT_eSPI and the rest", board["id"] == "acme_lovyan", board["id"])
        check("the others are named", sorted(board["also_listed_as"]) == ["acme_other", "acme_tft"], board.get("also_listed_as"))
        check("and a differing pin is recorded", any(other["id"] == "acme_other" and "backlight" in other["roles"] for other in board["disagrees"]),
              board.get("disagrees"))


def test_only_a_whole_consistent_pin_map_is_generated():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        good = entry("good", "https://example.org/g")
        tree(root, [good,
                    entry("no_size", "https://example.org/a", panel={"bus": "spi", "controller": "ST7789"}),
                    entry("no_driver", "https://example.org/b", panel={"width": 1, "height": 1, "bus": "spi", "controller": "XYZ123"}),
                    entry("rgb", "https://example.org/c", panel={"width": 1, "height": 1, "bus": "rgb", "controller": "ST7701"}),
                    entry("twice", "https://example.org/d", pins={"sck": 12, "mosi": 12, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 7}),
                    entry("flash_pin", "https://example.org/e", pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 35}),
                    entry("no_cs", "https://example.org/f", pins={"sck": 12, "mosi": 11, "dc": 9, "rst": 8, "backlight": 7})])
        offered, left_out = generator.plan(mksite.PANEL_DRIVES, root)
        check("the whole one is generated", list(offered) == ["good"], list(offered))
        why = {item["id"]: item["why"] for item in left_out}
        check("each of the others says why", sorted(why) == ["flash_pin", "no_cs", "no_driver", "no_size", "rgb", "twice"]
              and all(why.values()), why)


def planned(entries):
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, entries)
        offered, left_out = generator.plan(mksite.PANEL_DRIVES, root)
        return offered, {item["id"]: item["why"] for item in left_out}


def line_of(record):
    return mksite.board_setup(mksite.read_board_text(generator.render(record)), unverified_ok=True)


QSPI_PINS = {"sck": 47, "io0": 21, "io1": 48, "io2": 40, "io3": 39, "cs": 45}


def test_a_qspi_board_with_a_driver_is_generated():
    """HW-74, HW-68: a QSPI panel whose controller the image drives gets a file; the unstated reset and backlight are none."""
    qspi = {"width": 320, "height": 480, "bus": "qspi", "controller": "AXS15231B"}
    offered, why = planned([
        entry("amoled", "https://example.org/a", panel={**qspi, "controller": "CO5300"}, pins=QSPI_PINS),
        entry("lcd", "https://example.org/b", panel=qspi, pins={**QSPI_PINS, "rst": 4, "backlight": 1, "data": [21, 48, 40, 39]}),
        entry("no_driver", "https://example.org/c", panel={**qspi, "controller": "RM690B0"}, pins=QSPI_PINS),
        entry("no_io2", "https://example.org/d", panel=qspi, pins={key: pin for key, pin in QSPI_PINS.items() if key != "io2"}),
        entry("odd_data", "https://example.org/e", panel=qspi, pins={**QSPI_PINS, "data": [1, 2, 3, 4]})])
    check("the two with a driver and every needed pin are generated", sorted(offered) == ["amoled", "lcd"], (list(offered), why))
    check("the unstated reset and backlight are none, the line keeps its eighth field",
          "bus=qspi" in line_of(offered["amoled"]) and "sig=47,21,48,40,39,45,-1,-1 " in line_of(offered["amoled"]), line_of(offered["amoled"]))
    check("a stated reset and backlight travel", "sig=47,21,48,40,39,45,4,1 " in line_of(offered["lcd"]), line_of(offered["lcd"]))
    check("a controller with no QSPI driver says so", "no RM690B0 driver on qspi" in why.get("no_driver", ""), why)
    check("a missing data line and a data list that is not io0-io3 are refused", "io2" in why.get("no_io2", "") and "differ" in why.get("odd_data", ""), why)


def test_ili9488_on_spi_stays_refused_and_says_why():
    """HW-74: the panel opens an ILI9488 at 16 bits a pixel, which it does not take over SPI; on i80 it is driven."""
    parallel = {"sck": 0, "wr": 12, "rd": 11, "dc": 9, "cs": 10, "rst": 8, "backlight": 7, "data": [1, 2, 3, 4, 5, 6, 13, 14]}
    offered, why = planned([entry("serial", "https://example.org/a", panel={"width": 320, "height": 480, "bus": "spi", "controller": "ILI9488"}),
                            entry("parallel", "https://example.org/b", panel={"width": 320, "height": 480, "bus": "i80", "controller": "ILI9488"}, pins=parallel)])
    check("SPI is left out with the 16-bit reason", "serial" not in offered and "16 bits" in why.get("serial", ""), why)
    check("i80 is generated", "parallel" in offered, why)


def test_gpio_16_17_stay_free_unless_the_module_uses_them():
    """HW-74: the esp32 image enables no PSRAM, so only a module that wires GPIO 16/17 to PSRAM or flash reserves them."""
    pins = {"sck": 18, "mosi": 23, "miso": 19, "cs": 5, "dc": 16, "rst": 17, "backlight": 32}
    offered, why = planned([entry("plain", "https://example.org/a", mcu="ESP32", pins=pins),
                            entry("states_psram", "https://example.org/b", mcu="ESP32", pins=pins, module={"psram": True}),
                            entry("wrover_kit", "https://example.org/c", mcu="ESP32", pins=pins),
                            entry("named", "https://example.org/d", mcu="ESP32", pins=pins, board="Acme ESP32-PICO-D4 board"),
                            entry("octal_s3", "https://example.org/e", mcu="ESP32-S3", pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 36, "rst": 8, "backlight": 7})])
    check("a plain ESP32 takes 16 and 17", list(offered) == ["plain"], (list(offered), why))
    check("PSRAM, WROVER and PICO-D4 keep them reserved", all("on GPIO 1" in why.get(name, "") for name in ("states_psram", "wrover_kit", "named")), why)
    check("an S3 keeps GPIO 33-37 for its octal PSRAM", "GPIO 36" in why.get("octal_s3", ""), why)


def test_the_flash_a_source_states_is_written_with_that_source():
    """HW-54: module.flash_mb, else a part number in the names, goes into mcu: with where it came from; no source, no line."""
    def on(dc):
        return {"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": dc, "rst": 8, "backlight": 7}
    offered, _ = planned([entry("stated", "https://example.org/a", module={"flash_mb": 8}, pins=on(1)),
                          entry("named", "https://example.org/b", aliases=["ESP32-S3-WROOM-1-N16R8"], pins=on(2)),
                          entry("silent", "https://example.org/c", pins=on(4))])
    mcu = {ident: mksite.read_board_text(generator.render(record))["mcu"] for ident, record in offered.items()}
    check("a stated flash is written with the corpus as its source",
          mcu["stated"].get("flash_mb") == 8 and mcu["stated"].get("flash_source") == "corpus module.flash_mb", mcu["stated"])
    check("a part number gives 16 MB", mcu["named"].get("flash_mb") == 16 and "part number" in mcu["named"].get("flash_source", ""), mcu["named"])
    check("no source, no flash line", "flash_mb" not in mcu["silent"], mcu["silent"])


def test_two_long_ids_cut_to_one_word_stay_two_boards():
    prefix = "waveshare_esp32_s3_touch_amoled_"
    offered, why = planned([entry(prefix + "1_64", "https://example.org/a"), entry(prefix + "1_8", "https://example.org/b",
                                                                                   pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 6})])
    check("both are generated under distinct panel ids", len(offered) == 2 and all(len(ident) <= generator.ID_MAX for ident in offered), (list(offered), why))


def test_windowed_glass_is_generated_only_with_its_offset():
    """HW-74: an ST7735 needs the offset of its glass in controller RAM; it reaches the line with inversion and colour order."""
    small = {"width": 80, "height": 160, "bus": "spi", "controller": "ST7735"}
    offered, why = planned([entry("placed", "https://example.org/p", panel=dict(small, offset=[26, 1], invert=True, rgb_order="bgr"),
                                  touch={"controller": "STMPE610", "bus": "spi", "cs": 14}),
                            entry("unplaced", "https://example.org/u", panel=small)])
    check("an ST7735 with no stated offset is left out", list(offered) == ["placed"] and "RAM" in why.get("unplaced", ""), why)
    line = line_of(offered["placed"]).split()
    check("its offset, inversion and colour order reach the line", {"gap=26,1", "invert=1", "bgr=1"} <= set(line), line)
    check("an SPI touch keeps its own name", {"tctrl=STMPE610", "tcs=14"} <= set(line), line)


def test_a_hand_written_file_is_never_overwritten():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("mine", "https://example.org/m"), entry("theirs", "https://example.org/t")],
             {"mine.yml": "id: mine\nname: Mine\n"})
        (root / "boards" / "experimental").mkdir()
        (root / "boards" / "experimental" / "theirs.yml").write_text("# written by a person\nid: theirs\n")
        offered, left_out = generator.plan(mksite.PANEL_DRIVES, root)
        check("an id with a board file is left out", "mine" not in offered and any(item["id"] == "mine" for item in left_out))
        try:
            generator.write(root)
            refused = False
        except SystemExit as refusal:
            refused = "theirs.yml" in str(refusal)
        check("a file without the generated mark is refused, not replaced", refused)
        check("and kept as it was", (root / "boards" / "mine.yml").read_text() == "id: mine\nname: Mine\n"
              and (root / "boards" / "experimental" / "theirs.yml").read_text().startswith("# written by a person"))


def test_the_same_catalogue_writes_the_same_bytes_and_stale_files_go():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("a", "https://example.org/a"), entry("b", "https://example.org/b",
                    pins={"sck": 1, "mosi": 2, "miso": 3, "cs": 4, "dc": 5, "rst": 6, "backlight": 7})])
        generator.write(root)
        first = {path.name: path.read_bytes() for path in (root / "boards" / "experimental").iterdir()}
        generator.write(root)
        second = {path.name: path.read_bytes() for path in (root / "boards" / "experimental").iterdir()}
        check("deterministic", first == second and "a.yml" in first and "boards.json" in first, sorted(first))
        check("check agrees", generator.write(root, check=True))
        (root / "boards" / "experimental" / "a.yml").write_text(first["a.yml"].decode().replace("sck: 12", "sck: 14"))
        check("check fails on a changed file", not generator.write(root, check=True))
        generator.write(root)
        tree_entries = json.loads((root / "boards" / "reference" / "esp32-display-pinmaps.yaml").read_text())
        (root / "boards" / "reference" / "esp32-display-pinmaps.yaml").write_text(json.dumps({"boards": tree_entries["boards"][:1]}))
        generator.write(root)
        check("a board the catalogue no longer yields is removed", not (root / "boards" / "experimental" / "b.yml").exists())


def test_every_committed_board_gives_a_line_the_page_sends():
    check("boards/experimental matches the catalogue", generator.write(check=True))
    files = sorted((ROOT / "boards" / "experimental").glob("*.yml"))
    check("there are experimental boards", len(files) > 20, len(files))
    hand = {path.stem for path in (ROOT / "boards").glob("*.yml")}
    ids = []
    for path in files:
        board = mksite.read_board(path)
        line = mksite.board_setup(board, unverified_ok=True)
        ids.append(board["id"])
        ok = line and line.startswith("id=" + board["id"] + " ") and len(line.encode()) <= 511 and len(board["id"]) <= 31
        check(f"{path.stem}: a line of at most 511 bytes under a 31-character id", ok, line)
        check(f"{path.stem}: experimental, unverified, sourced",
              board.get("experimental") is True and board["panel"]["unverified"] is True and board["mcu"]["unverified"] is True
              and str(board.get("source", "")).startswith(("http", "the add-on")), board.get("source"))
    check("ids are unique and none is a hand-written board's", len(set(ids)) == len(ids) and not set(ids) & hand)
    catalogue = json.loads((ROOT / "boards" / "experimental" / "boards.json").read_text())
    check("the artifact is versioned and holds a line per board", catalogue["format"] == "board-catalogue" and catalogue["v"] == 1
          and len(catalogue["boards"]) == len(files) and all(board["setup"] and board["source"] for board in catalogue["boards"]))


def main():
    for test in (test_one_physical_board_is_one_file_from_the_best_source, test_only_a_whole_consistent_pin_map_is_generated,
               test_a_qspi_board_with_a_driver_is_generated, test_ili9488_on_spi_stays_refused_and_says_why,
               test_gpio_16_17_stay_free_unless_the_module_uses_them,
               test_the_flash_a_source_states_is_written_with_that_source, test_two_long_ids_cut_to_one_word_stay_two_boards,
               test_windowed_glass_is_generated_only_with_its_offset,
               test_a_hand_written_file_is_never_overwritten, test_the_same_catalogue_writes_the_same_bytes_and_stale_files_go,
               test_every_committed_board_gives_a_line_the_page_sends):
        print(test.__name__)
        test()
    print(f"\n{'FAILED: ' + str(len(failures)) if failures else 'ok'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
