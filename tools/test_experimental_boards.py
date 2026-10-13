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
               test_a_hand_written_file_is_never_overwritten, test_the_same_catalogue_writes_the_same_bytes_and_stale_files_go,
               test_every_committed_board_gives_a_line_the_page_sends):
        print(test.__name__)
        test()
    print(f"\n{'FAILED: ' + str(len(failures)) if failures else 'ok'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
