#!/usr/bin/env python3
# @req HW-145
"""Tests for tools/boardview.py on small synthetic board trees, and on the committed sources."""
import copy
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parent))
import boardview  # noqa: E402
import derived_cache  # noqa: E402

fails = []


def check(ok, what):
    if not ok:
        fails.append(what)


FILE = """# widget board
#   [D] example.org/widget, retrieved 2026-10-01
id: widget-one
name: Widget One
vendor: Acme
aliases: [widget_one_v2, widget_old]
mcu:
  chip: ESP32-S3
  flash_mb: 16        # [D]
  psram_mb: none
  unverified: false
panel:
  interface: spi
  controller: ST7789
  width: 240
  height: 320
  pins: {sck: 12, mosi: 11, cs: 10, dc: 9, rst: none, backlight: 8}
touch:
  controller: CST816
  addr: "0x15"
  bus: i2c
  pins: {sda: 4, scl: 5, int: 6, rst: none}
peripherals:
  - {name: imu, part: QMI8658, bus: touch, addr: "0x6B"}
revisions:
  - {id: a, controller: ST7789, reference: widget_one}
  - {id: b, controller: GC9307, reference: widget_one_v2}
  - {id: c, controller: GC9A01}
"""

ROW = """id: widget_one
vendor: Acme
mcu: ESP32-S3
module: {flash_mb: 8}
panel: {bus: spi, controller: ST7789, width: 240, height: 320}
pins: {sck: 12, mosi: 11, cs: 10, dc: 9, rst: -1, backlight: 7}
touch: {bus: i2c, controller: CST816, sda: 4, scl: 5, int: 6, rst: -1, addr: '0x15'}
provenance:
  lib:src/widget.h: {mcu: 3, panel.bus: 5, pins.backlight: 12, module.flash_mb: 4}
  manual: {touch.controller: entry}
"""

ROW_TWO = """id: widget_one_v2
vendor: Acme
mcu: ESP32-S3
panel: {bus: spi, controller: GC9307, width: 240, height: 320}
touch: {controller: FT6336, addr: '0x38'}
"""

ROW_OLD = """id: widget_old
mcu: ESP32-S3
"""

ROW_ALONE = """id: gadget_two
board: Gadget Two
aliases: [GADGET-TWO, cheap display, shared name]
mcu: ESP32
module: {psram: true}
panel: {bus: rgb, controller: ST7701}
"""

ROW_SIBLING = """id: gadget_three
aliases: [shared name]
mcu: ESP32
"""


def tree(directory, board_files=(FILE,), rows=(ROW, ROW_TWO, ROW_OLD, ROW_ALONE, ROW_SIBLING), harvest=(), documents=None):
    root = Path(directory)
    (root / "reference" / "boards").mkdir(parents=True)
    for text in board_files:
        (root / f"{yaml.safe_load(text)['id']}.yml").write_text(text)
    for text in rows:
        (root / "reference" / "boards" / f"{yaml.safe_load(text)['id']}.yaml").write_text(text)
    (root / "reference" / "disagreements.json").write_text(json.dumps({"format": "board-disagreements", "v": 1, "disagreements": list(harvest)}))
    (root / "reference" / "corpus.yaml").write_text("schema: 2\nsources:\n- {key: lib, repository: https://example.org/lib, commit: abc, licence: MIT}\n")
    if documents:
        (root / "documents.yaml").write_text(yaml.safe_dump({"boards": documents}))
    return root


def build(**options):
    with tempfile.TemporaryDirectory() as directory:
        return boardview.build_bundle(tree(directory, **options))


def record(bundle, identifier):
    return next(each for each in bundle["boards"] if each["id"] == identifier)


def check_merge_and_aliases():
    bundle = build()
    ids = [each["id"] for each in bundle["boards"]]
    check(ids == ["gadget_three", "gadget_two", "widget-one"], f"one record per board, the board file's id first: {ids}")
    one = record(bundle, "widget-one")
    check(one["aliases"] == ["widget_old", "widget_one", "widget_one_v2"], f"the reference spelling and the file's aliases resolve to the record: {one['aliases']}")
    check(one["layers"] == {"curated": "boards/widget-one.yml", "reference": ["widget_old", "widget_one", "widget_one_v2"]}, "the record names both layers, and a row only the file's `aliases` links is merged")
    two = record(bundle, "gadget_two")
    check(two["aliases"] == ["GADGET-TWO"] and "cheap display" in two["labels"], "an id-shaped name is an alias, a phrase a label")
    check("shared name" in two["labels"] and "shared name" not in two["aliases"], "a name two boards list resolves to neither")
    check(boardview.find(bundle, "WIDGET.ONE")["id"] == "widget-one", "a lookup is blind to case and separators")
    check(not boardview.bundle_problems(bundle), f"a clean tree has no problems: {boardview.bundle_problems(bundle)}")


def check_revisions():
    one = record(build(), "widget-one")
    check([each["id"] for each in one["revisions"]] == ["a", "b", "c"], "the file's revisions are the record's")
    linked = one["revisions"][1]
    check(linked["reference"] == "widget_one_v2" and linked["facts"]["touch_part"]["value"] == "FT6336", "a revision carries what its reference row states differently")
    check(list(one["revisions"][0]["facts"]) == ["display_controller"], "the default revision adds nothing its row says: those are the record's own")
    check(one["revisions"][2]["facts"]["display_controller"]["value"] == "GC9A01", "a revision without a row carries its own controller")
    check(one["facts"]["display_controller"]["value"] == "ST7789", "the record's facts are the default revision's")


def check_three_states():
    bundle = build()
    one, two = record(bundle, "widget-one"), record(bundle, "gadget_two")
    check(one["facts"]["psram_mb"]["state"] == "none" and one["facts"]["psram_mb"]["value"] == 0, "`psram_mb: none` is a none, 0")
    check(one["facts"]["battery"] == boardview.UNKNOWN, "a file that says nothing about a battery is unknown")
    silent = record(build(board_files=(FILE.replace("  psram_mb: none\n", ""),)), "widget-one")
    check(silent["facts"]["psram_mb"] == boardview.UNKNOWN and boardview.view(silent)["psram_mb"] is None, "a file with no PSRAM line is unknown, not none")
    check(two["facts"]["psram_mb"] == boardview.UNKNOWN, "`psram: true` without a size does not become a size or a none")
    check(two["facts"]["touch_part"]["state"] == "unknown", "a reference entry with no touch is unknown, not none")
    check(boardview.view(two)["touch_part"] is None and boardview.view(two)["touch_pins"] is None, "the derived view keeps unknown as null")
    check(boardview.view(one)["psram_mb"] == 0, "the derived view keeps a stated none as 0")
    check(one["facts"]["display_pins"]["value"]["rst"] == "none", "a pin a source says is not connected is the word none")
    nothing = build(board_files=(FILE.replace("touch:\n  controller: CST816\n  addr: \"0x15\"\n  bus: i2c\n  pins: {sda: 4, scl: 5, int: 6, rst: none}\n", "touch: none\n"),))
    parts = [record(nothing, "widget-one")["facts"][name] for name in ("touch_part", "touch_addr", "touch_pins")]
    check([each["state"] for each in parts] == ["none"] * 3 and [each["value"] for each in parts] == ["none", [], {}], "`touch: none` is none in every touch fact")


SIZED = """id: sized_four
mcu: ESP32-S3
module: {psram: true, psram_mb: 8}
provenance:
  vendor:https://example.org/wiki: {licence: 'facts only; read 2026-10-01', module.psram_mb: page}
"""

ABSENT = """id: bare_five
mcu: ESP32-C5
module: {psram_mb: 0}
none:
  touch: Touch is not present
  psram_mb: No onboard PSRAM
provenance:
  vendor:https://example.org/ref.md: {licence: 'facts only; read 2026-10-01', none.touch: 17, none.psram_mb: 13}
"""


def check_reference_size_and_explicit_none():
    bundle = build(board_files=(), rows=(SIZED, ABSENT))
    sized, bare = record(bundle, "sized_four"), record(bundle, "bare_five")
    check(sized["facts"]["psram_mb"]["state"] == "value" and sized["facts"]["psram_mb"]["value"] == 8, "a reference `module.psram_mb` is a value")
    check(sized["facts"]["psram_mb"]["source"] == ["vendor:https://example.org/wiki: page"], f"and cites its provenance: {sized['facts']['psram_mb']['source']}")
    check(bare["facts"]["psram_mb"]["state"] == "none" and bare["facts"]["psram_mb"]["value"] == 0, "`none: {psram_mb: ...}` is a none, and a size of 0 is no size")
    parts = [bare["facts"][name] for name in ("touch_part", "touch_addr", "touch_pins")]
    check([each["state"] for each in parts] == ["none"] * 3 and [each["value"] for each in parts] == ["none", [], {}], "`none: {touch: ...}` is none in every touch fact")
    check(bare["facts"]["touch_part"]["source"] == ["vendor:https://example.org/ref.md:17"] and bare["facts"]["psram_mb"]["source"] == ["vendor:https://example.org/ref.md:13"], "a reference none cites its own line")
    check(bare["facts"]["touch_part"]["layer"] == "reference" and bare["facts"]["battery"] == boardview.UNKNOWN, "a none names only what it says: the rest stays unknown")
    check(boardview.view(bare)["touch_pins"] == {} and boardview.view(bare)["battery"] is None, "the derived view keeps the stated none and the unknown apart")
    check(not boardview.bundle_problems(bundle), f"a reference none bundle is clean: {boardview.bundle_problems(bundle)}")


def check_none_against_value_is_a_disagreement():
    def disagreements(file_text, row_text):
        return {each["field"]: each for each in record(build(board_files=(file_text,), rows=(row_text,)), "widget-one")["disagreements"] if "curated" in each}
    none_row = "id: widget_one\nnone: {touch: no touch, psram_mb: no PSRAM}\n"
    found = disagreements(FILE, none_row)
    check(set(found) == {"touch_part", "touch_addr", "touch_pins"}, f"a curated touch against a reference none differs on each touch fact: {sorted(found)}")
    check(found["touch_part"]["curated"]["value"] == "CST816" and found["touch_part"]["reference"]["value"] == "none", "both sides are kept, the none as the word")
    check(record(build(board_files=(FILE,), rows=(none_row,)), "widget-one")["facts"]["touch_part"]["value"] == "CST816", "the curated value stands")
    sized = "id: widget_one\nmodule: {psram_mb: 8}\n"
    found = disagreements(FILE, sized)
    check(set(found) == {"psram_mb"} and found["psram_mb"]["curated"]["value"] == "none" and found["psram_mb"]["reference"]["value"] == 8, f"a curated none against a reference size differs: {found}")
    check(record(build(board_files=(FILE,), rows=(sized,)), "widget-one")["facts"]["psram_mb"]["state"] == "none", "the curated none stands")
    stated_size = FILE.replace("psram_mb: none", "psram_mb: 16")
    found = disagreements(stated_size, none_row)
    check(found["psram_mb"]["curated"]["value"] == 16 and found["psram_mb"]["reference"]["value"] == "none", "a curated size against a reference none differs")
    check(disagreements(FILE, "id: widget_one\nnone: {psram_mb: no PSRAM}\n") == {}, "a none on both sides agrees")
    check("psram_mb" not in disagreements(FILE, "id: widget_one\n"), "a layer that is silent is no disagreement")


def check_unknown_never_none():
    bundle = build()
    for each in bundle["boards"]:
        for name, value in boardview.view(each).items():
            check((value is None) == (each["facts"][name]["state"] == "unknown"), f"{each['id']}.{name}: the view is null exactly while unknown")
    broken = copy.deepcopy(bundle)
    unknown = next(fact for fact in record(broken, "gadget_two")["facts"].values() if fact["state"] == "unknown")
    unknown["value"] = 0
    check(any("unknown has a value" in problem for problem in boardview.bundle_problems(broken)), "an unknown turned into 0 is refused")
    stated_none = copy.deepcopy(bundle)
    record(stated_none, "widget-one")["facts"]["psram_mb"]["value"] = None
    check(any("none must read" in problem for problem in boardview.bundle_problems(stated_none)), "a none that lost its form is refused")
    unsourced = copy.deepcopy(bundle)
    record(unsourced, "widget-one")["facts"]["chip"]["source"] = []
    check(any("no source" in problem for problem in boardview.bundle_problems(unsourced)), "a value without a source is refused")


def check_sources():
    one = record(build(), "widget-one")
    check(one["facts"]["flash_mb"]["source"] == ["boards/widget-one.yml:9 [D]"], f"a curated fact cites file and line and the legend tags: {one['facts']['flash_mb']['source']}")
    check(one["facts"]["flash_mb"]["unverified"] is False and one["facts"]["chip"]["unverified"] is False, "`unverified: false` is carried")
    check(one["facts"]["touch_part"]["unverified"] is True, "a block that does not say verified is unverified")
    two = record(build(), "gadget_two")
    check(two["facts"]["chip"]["layer"] == "reference" and two["facts"]["chip"]["source"] == ["boards/reference/boards/gadget_two.yaml"], "a reference fact with no provenance cites its file")
    reference = record(build(rows=(ROW,), board_files=(), documents=None), "widget_one")
    check(reference["facts"]["display_bus"]["source"] == ["lib:src/widget.h:5"] and reference["facts"]["flash_mb"]["source"] == ["lib:src/widget.h:4"], "a reference fact cites its provenance block and line")
    check(reference["facts"]["touch_part"]["manual"] is True, "a value the reference cites as manual says so")


def check_disagreements_and_overrides():
    one = record(build(), "widget-one")
    fields = {each["field"]: each for each in one["disagreements"] if "curated" in each}
    check(set(fields) == {"flash_mb", "display_pins"}, f"a difference between the layers is recorded: {sorted(fields)}")
    check(fields["flash_mb"]["curated"]["value"] == 16 and fields["flash_mb"]["reference"]["value"] == 8 and fields["flash_mb"]["override"] is None, "both values and sources are kept, with no reason yet")
    check(one["facts"]["flash_mb"]["value"] == 16, "the curated value stands")
    check(boardview.summarise(build()["boards"], {})["disagreements_without_override"] >= 1, "an unexplained difference is counted")
    reasoned = FILE.replace("revisions:", "overrides:\n  - {field: flash_mb, value: 16, reason: the module label reads N16, source: photo}\nrevisions:")
    explained = record(build(board_files=(reasoned,)), "widget-one")
    flash = next(each for each in explained["disagreements"] if each["field"] == "flash_mb")
    check(flash["override"]["reason"] == "the module label reads N16" and explained["facts"]["flash_mb"]["override"]["source"] == "photo", "an override attaches its reason to the difference")
    check(not boardview.bundle_problems(build(board_files=(reasoned,))), "a complete override is accepted")
    bare = FILE.replace("revisions:", "overrides:\n  - {field: flash_mb, value: 16, source: photo}\nrevisions:")
    check(any("lacks reason" in problem for problem in boardview.bundle_problems(build(board_files=(bare,)))), "an override without a reason is refused")
    stale = FILE.replace("revisions:", "overrides:\n  - {field: flash_mb, value: 32, reason: r, source: s}\nrevisions:")
    check(any("override of flash_mb" in problem for problem in boardview.bundle_problems(build(board_files=(stale,)))), "an override that no longer matches the record is refused")
    named = FILE.replace("revisions:", "disagreements:\n  - {field: p5, this: a, other: b, source: label}\nrevisions:")
    check(any(each.get("other") == "b" and each["layer"] == "curated" for each in record(build(board_files=(named,)), "widget-one")["disagreements"]), "a disagreement a board file records is in the record")
    harvest = {"board": "widget_one", "field": "touch.controller", "manual": {"value": "X", "source": "entry"}, "harvested": {"value": "Y"}, "first_seen": "2026-10-01"}
    check(any(each.get("layer") == "reference" for each in record(build(harvest=[harvest]), "widget-one")["disagreements"]), "the reference's own disagreement lands on the board")


def check_verified():
    declared = FILE.replace("name: Widget One", "name: Widget One\nverified: true")
    problems = boardview.bundle_problems(build(board_files=(declared,)))
    check(any("declared verified but battery is unknown" in problem for problem in problems), f"a verified board with an unknown scan fact is refused: {problems[:2]}")
    check(not any("declared verified" in problem for problem in boardview.bundle_problems(build())), "an undeclared board may have unknown facts")


def check_regeneration_keeps_hand_values():
    with tempfile.TemporaryDirectory() as directory:
        root = tree(directory)
        before = {path: hashlib.sha256(path.read_bytes()).hexdigest() for path in root.rglob("*") if path.is_file()}
        first = boardview.bundle_text(boardview.build_bundle(root))
        second = boardview.bundle_text(boardview.build_bundle(root))
        check(first == second, "building twice writes the same bytes")
        check(before == {path: hashlib.sha256(path.read_bytes()).hexdigest() for path in root.rglob("*") if path.is_file()}, "a build never writes its sources")
        row = root / "reference" / "boards" / "widget_one.yaml"
        row.write_text(row.read_text().replace("flash_mb: 8", "flash_mb: 4").replace("controller: CST816", "controller: CST999"))
        again = record(boardview.build_bundle(root), "widget-one")
        check(again["facts"]["flash_mb"]["value"] == 16 and again["facts"]["touch_part"]["value"] == "CST816", "a changed harvested value never replaces a curated one")
        check(next(each for each in again["disagreements"] if each["field"] == "flash_mb")["reference"]["value"] == 4, "the new harvested value is recorded beside it")


def check_bundle_is_generated_not_committed():
    """CI-42: the bundle is built from the sources by every reader, in the same bytes twice, and no file of git holds it."""
    with tempfile.TemporaryDirectory() as directory:
        root = tree(directory)
        first = boardview.bundle_text(boardview.build_bundle(root))
        check(first == boardview.bundle_text(boardview.build_bundle(root)), "the same sources give the same bytes")
        (root / "widget-one.yml").write_text(FILE.replace("flash_mb: 16", "flash_mb: 32"))
        check(first != boardview.bundle_text(boardview.build_bundle(root)), "a changed board file changes the bundle")
    tracked = subprocess.run(["git", "ls-files", "--recurse-submodules", "--", "boards/board-data.json", "boards/reference/INDEX.md"], cwd=boardview.ROOT,
                             capture_output=True, text=True, check=True).stdout.split()
    check(tracked == [], f"generated files are in git: {tracked}")
    written = Path(tempfile.mkdtemp()) / "out.json"
    done = subprocess.run([sys.executable, str(Path(boardview.__file__)), str(written)], capture_output=True, text=True)
    check(done.returncode == 0 and written.read_text() == boardview.bundle_text(boardview.bundle()), f"boardview.py PATH writes the bundle: {done.stderr[-200:]}")


def check_derived_cache():
    """CI-42: a derived value is reused while its inputs keep their size and time, and made again when one changes."""
    with tempfile.TemporaryDirectory() as scratch:
        previous, tempfile.tempdir = tempfile.tempdir, scratch
        try:
            source, made = Path(scratch) / "source.txt", []
            source.write_text("one")
            keep = lambda: made.append(1) or source.read_text()   # noqa: E731
            first = derived_cache.cached("probe", [source], keep)
            check(derived_cache.cached("probe", [source], keep) == first == "one" and len(made) == 1, "an unchanged input is reused")
            source.write_text("three")
            check(derived_cache.cached("probe", [source], keep) == "three" and len(made) == 2, "a changed input is made again")
            check(len(list(derived_cache.directory().glob("probe-*.pickle"))) == 1, "the old value is removed")
        finally:
            tempfile.tempdir = previous


def check_documents():
    link = {"kind": "wiki", "url": "https://example.org/w", "match": "exact"}
    bundle = build(documents={"widget-one": [link], "widget_one": [link], "ghost": [link]})
    check(record(bundle, "widget-one")["documents"] == [link], "links listed under two spellings of one board are listed once")
    check(any("ghost" in problem for problem in boardview.bundle_problems(bundle)), "a document list for no board is refused")


def check_committed_sources():
    bundle = boardview.build_bundle()
    summary = bundle["summary"]
    boards = list(boardview.ROOT.glob("boards/*.yml"))
    documents = [yaml.safe_load(path.read_text()) for path in (boardview.ROOT / "boards/reference/boards").glob("*.yaml")]
    flagged = {each["id"] for each in documents if any(each.get(flag) for flag in boardview.NO_CANDIDATE)}
    check(summary["board_files"] == len(boards) and summary["reference_entries"] == len(documents) - len(flagged), "every input file is read but the driver-only ones and the wiring examples")
    check(flagged and not flagged & {each["id"] for each in bundle["boards"]}, "a driver-only entry or a wiring example is no record of the bundle (HW-155)")
    spellings = [{boardview.normal(name) for name in [each["id"], *each["aliases"]]} for each in bundle["boards"]]
    check(sum(len(each) for each in spellings) == len(set().union(*spellings)), "no name resolves to two boards")
    covered = set().union(*spellings)
    check(all(boardview.normal(row) in covered for each in bundle["boards"] for row in each["layers"]["reference"]), "every reference entry lands in a record")
    check(not boardview.bundle_problems(bundle), f"the committed sources build a clean bundle: {boardview.bundle_problems(bundle)[:3]}")


def main():
    for test in (check_merge_and_aliases, check_revisions, check_three_states, check_reference_size_and_explicit_none,
                 check_none_against_value_is_a_disagreement, check_unknown_never_none, check_sources,
                 check_disagreements_and_overrides, check_verified, check_regeneration_keeps_hand_values, check_bundle_is_generated_not_committed, check_derived_cache,
                 check_documents, check_committed_sources):
        test()
    if fails:
        print(f"{len(fails)} problem(s):")
        for each in fails:
            print("  -", each)
        return 1
    print("boardview ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
