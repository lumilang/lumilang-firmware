#!/usr/bin/env python3
# @req HW-150 @req HW-151 @req HW-155 @req HW-160 @req HW-161 @req HW-173 @req CI-42 @req HW-207 @req HW-236 @req HW-274
"""Tests for tools/hwsupport.py: the manifest is generated and not committed, the manifest equals the tables it is read from, a table row
added or removed moves boards, and an exception or a blocked node without an issue fails. Host only: nothing here ran on glass."""
import copy
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

import yaml
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import boardgen  # noqa: E402
import hwsupport  # noqa: E402
import driver_table  # noqa: E402
import classifier  # noqa: E402

fails = []


def check(ok, what):
    if not ok:
        fails.append(what)


def generated_not_committed(manifest, directory):
    """CI-42: no file of git holds the manifest, git ignores its path, `generate` writes what `build` returns, and no other tool names the file."""
    def git(*words):
        return subprocess.run(["git", *words], cwd=hwsupport.ROOT, capture_output=True, text=True)
    name = str(hwsupport.MANIFEST.relative_to(hwsupport.ROOT))
    # boards/ is a submodule: ask the repository that holds the file
    check((hwsupport.MANIFEST.parent / ".git").exists(), f"{hwsupport.MANIFEST.parent} is not checked out (git submodule update --init)")
    held = subprocess.run(["git", "ls-files", "--", hwsupport.MANIFEST.name], cwd=hwsupport.MANIFEST.parent, capture_output=True, text=True)
    ignored = subprocess.run(["git", "check-ignore", "-q", "--", hwsupport.MANIFEST.name], cwd=hwsupport.MANIFEST.parent)
    check(held.returncode == 0 and held.stdout.strip() == "", f"{name} is committed")
    check(ignored.returncode == 0, f"{name} is not git-ignored")
    target = Path(directory) / "manifest.json"
    done = subprocess.run([sys.executable, str(Path(hwsupport.__file__)), "generate", str(target)], capture_output=True, text=True)
    check(done.returncode == 0 and target.read_text() == hwsupport.text_of(manifest), f"hwsupport.py generate differs from build(): {done.stderr[-200:]}")
    readers = [path for path in git("grep", "--recurse-submodules", "-l", "--fixed-strings", name, "--", "tools", ".github", "boards", "plugin", "panel", "lumilang").stdout.split()
               if path not in ("tools/hwsupport.py", "tools/test_hwsupport.py")]
    check(readers == [], f"{readers} read {name}; they call hwsupport.build() instead")


def first_match(tokens, name):
    """board_io_select.c's rule restated: the first row with a token the name contains, case blind."""
    return next((family for row_tokens, family in tokens if any(token.lower() in name.lower() for token in row_tokens)), "unknown")


def rows_equal_tables(manifest, directory):
    """HW-150: each driver, switch, touch, expander and RGB row has a code row and the reverse, asked of the compiled code."""
    switches = set(driver_table.kconfig_switches()) - driver_table.ROWLESS_SWITCHES - {"BOARD_IO_STORAGE", "BOARD_IO_DRIVER_EPD_PARALLEL"}   # no display driver rows
    check({row["switch"].removeprefix("CONFIG_") for row in manifest["display"]["rows"]} == switches, "driver rows and Kconfig switches differ")
    oracle = hwsupport.Oracle(directory, [])
    names = oracle.ask("touch_names").splitlines()
    check(sorted(names) == sorted(row["family"] for row in manifest["touch"]["families"]), f"touch families differ from the code's {names}")
    for token, family in manifest["display"]["name_tokens"]:
        check(oracle.panel_and_touch(token)[0] == family, f"name token {token} is not {family} in the compiled code")
    for chip, kind in manifest["expanders"]:
        check(oracle.expander(chip) == kind, f"expander token {chip} is not {kind} in the compiled code")
    for prefix, init in manifest["display"]["rgb_controllers"]:
        check(oracle.rgb_init(prefix) == ("1" if init == "bus" else "0"), f"RGB controller {prefix} init {init} differs from the compiled code")


def classifier_agrees_with_tokens(manifest, results, directory):
    """HW-150: for every controller, touch part and expander chip of the corpus the manifest's tokens give the compiled answer."""
    oracle = hwsupport.Oracle(directory, [])
    panel_tokens = [([token], family) for token, family in manifest["display"]["name_tokens"]]
    touch_tokens = [(row["tokens"], row["family"]) for row in manifest["touch"]["families"]]
    for ident, board, entry in hwsupport.load_boards():
        source = board if board is not None else entry
        panel, touch = source.get("panel") or {}, source.get("touch") or {}
        name = hwsupport.controller_text(panel.get("controller"))
        check(oracle.panel_and_touch(name)[0] == first_match(panel_tokens, name), f"{ident}: controller {name!r} reads differently in the code")
        part = str(touch.get("controller") or "")
        check(oracle.panel_and_touch(part)[1].lower() == first_match(touch_tokens, part).lower(), f"{ident}: touch {part!r} reads differently in the code")
        for each in source.get("expanders") or []:
            chip = str(each.get("chip") or "")
            expected = next((kind for token, kind in manifest["expanders"] if token.lower() in chip.lower()), "none" if not chip.strip() else "refused")
            check(oracle.expander(chip) == expected, f"{ident}: expander {chip!r} reads differently in the code")


def rebuilt_without(directory, family):
    """The manifest of a copy of board_io_panel.c with `family`'s driver row removed."""
    source = driver_table.TABLE_SOURCE.read_text()
    row = re.search(r"#if CONFIG_\w+\n\s+\{BOARD_IO_PANEL_%s, [^\n]*\n#endif\n" % family, source)
    copy_path = Path(directory) / "board_io_panel.c"
    copy_path.write_text(source.replace(row.group(0), ""))
    real = driver_table.TABLE_SOURCE
    driver_table.TABLE_SOURCE = copy_path
    try:
        return hwsupport.build(tempfile.mkdtemp(dir=directory))[0]
    finally:
        driver_table.TABLE_SOURCE = real


def growth(manifest, directory):
    """HW-150: a driver row removed from a copy of the table blocks boards; the real table, set against it, unlocks them."""
    smaller = rebuilt_without(directory, "ST7789")
    check(len(smaller["display"]["rows"]) == len(manifest["display"]["rows"]) - 1, "the copy lost its ST7789 row")
    lines = hwsupport.differences(smaller, manifest)
    unlocked = [ident for ident, each in manifest["verdicts"].items() if each["verdict"] == "supported" and smaller["verdicts"][ident]["verdict"] != "supported"]
    check(unlocked, "a driver row added unlocked no board")
    for ident in unlocked:
        check(all(blocked["node"].startswith("controller:ST7789") for blocked in smaller["verdicts"][ident]["blocked"]), f"{ident} moved for another reason than the row")
    check(re.search(r"unlocks [1-9]\d* board", lines[-1]), "the diff counts the boards a row unlocks")
    check(any(line.startswith("manifest section display changed") for line in lines), "the diff names the changed section")


def exceptions_need_issues(manifest):
    """HW-150 HW-151: an exception or a blocked node without an issue fails; the generated manifest has none."""
    check(hwsupport.missing_issues(manifest) == [], f"issues missing: {hwsupport.missing_issues(manifest)}")
    bare = copy.deepcopy(manifest)
    bare["exceptions"][0].pop("issue", None)
    check(hwsupport.missing_issues(bare), "an exception without an issue did not fail")
    unmapped = copy.deepcopy(manifest)
    unmapped["classes"].pop("pmic")
    unmapped["verdicts"] = {ident: {**each, "blocked": [{**blocked, "issue": None} if blocked["node"].startswith("pmic") else blocked for blocked in each["blocked"]]}
                            for ident, each in manifest["verdicts"].items()}
    check(any(line.startswith("class pmic") or line.startswith("pmic") for line in hwsupport.missing_issues(unmapped)), "a blocked node without an issue did not fail")
    for row in manifest["exceptions"]:
        prefix, bus = row["node"].split(":")[1].upper().split("@")
        users = [ident for ident, each in manifest["verdicts"].items()
                 if any(blocked["node"].upper().startswith(f"CONTROLLER:{prefix}") and blocked["node"].endswith(f"@{bus.lower()}") for blocked in each["blocked"])]
        check(users, f"exception {row['node']} blocks no board, so it is stale")


def pilot_boards(manifest):
    """HW-151: the twelve boards of the design, each at its verdict."""
    verdicts = manifest["verdicts"]
    expect = {"m5stack-tab5": "supported", "esp32-4848s040c": "supported", "waveshare-esp32-s3-smart-86-box": "supported",
              "elecrow_crowpanel_epaper_42": "supported", "ad35_s3": "unknown", "adafruit_35_featherwing": "unknown",
              "elecrow_crowpanel_hmi_35": "blocked", "m5stack_cores3": "blocked", "esp32_8048s043r": "supported",
              "waveshare_esp32_p4_wifi6_touch_lcd_10_1": "supported", "adafruit_feather_esp32s2_tft": "blocked", "lilygo_t_rgb": "unknown"}
    for ident, verdict in expect.items():
        check(verdicts[ident]["verdict"] == verdict, f"{ident} is {verdicts[ident]['verdict']}, not {verdict}")
    check([each["issue"] for each in verdicts["elecrow_crowpanel_hmi_35"]["blocked"]] == ["display-fleet#2548"], "hmi_35 is not blocked on display-fleet#2548")
    check(verdicts["adafruit_35_featherwing"]["borrowed"] == [] and verdicts["adafruit_35_featherwing"]["blocked"] == [], "the featherwing, an HX8357D, is not on the HX8357D init of its own")
    check(verdicts["tft_espi_setup13_ili9481_parallel"]["borrowed"] == ["controller:ILI9481@i80"], "the ILI9481 board does not borrow the ILI9341 init")
    check(verdicts["esp32_8048s043r"]["touch"] == "blocked", "the 8048S043R touch is not blocked (XPT2046 on an S3)")
    check(verdicts["adafruit_feather_esp32s2_tft"]["blocked"][0]["node"] == "target:ESP32-S2", "the S2 board is not blocked on its target")
    check(verdicts["ad35_s3"]["unknown"] == ["expander:wiring"], "ad35_s3 does not list only its four-pin expander backlight (its size is sourced)")


def borrowed_levels(verdicts, held):
    """Each borrowing board sits on a bus the ILI9341 driver covers and at the verdict its other facts give."""
    for ident, each in held.items():
        check(all(node.startswith("controller:") and node.split("@")[1] in ("spi", "i80") for node in each["borrowed"]), f"{ident} borrows {each['borrowed']}")
        check(each["verdict"] == ("unknown" if each["unknown"] else "blocked" if each["blocked"] else "borrowed"), f"{ident} is {each['verdict']} with borrowed {each['borrowed']}")
    check(verdicts["esp_wrover_kit"]["verdict"] == "borrowed", "esp_wrover_kit (ST7789 / ILI9341, no missing fact) is not at the borrowed level")
    for ident, node in {"jc4827w543c": "NV3041A@qspi", "tft_espi_setup17_epaper": "EPD@spi", "elecrow_crowpanel_146_rotary": "JD9855@spi"}.items():
        check(verdicts[ident]["borrowed"] == [] and any(blocked["node"] == "controller:" + node for blocked in verdicts[ident]["blocked"]), f"{ident} is not blocked on {node}")
    check("controller:GC9107@spi" not in [each["node"] for each in verdicts["m5stack_atoms3"]["blocked"]], "m5stack_atoms3 is still blocked on the GC9107 controller")
    check(all(each["borrowed"] == [] for each in verdicts.values() if each["verdict"] == "supported"), "a supported board borrows an init")


def borrowed_boards(manifest, directory):
    """A controller the panel sends the ILI9341 init is borrowed, not blocked; a missing fact, an own-issue class or a bus without ILI9341 keeps it from borrowing."""
    verdicts = manifest["verdicts"]
    held = {ident: each for ident, each in verdicts.items() if each["borrowed"]}
    check(held, "no board borrows the ILI9341 init, so nothing here is tested")
    borrowed_levels(verdicts, held)
    smaller = rebuilt_without(directory, "ILI9341")
    check(all(smaller["verdicts"][ident]["borrowed"] == [] and smaller["verdicts"][ident]["verdict"] != "borrowed" for ident in held), "boards still borrow the ILI9341 init without its driver row")
    check(smaller["verdicts"]["esp_wrover_kit"]["verdict"] == "blocked", "esp_wrover_kit is not blocked once the panel carries no ILI9341 driver")
    narrow = copy.deepcopy(manifest)
    for row in narrow["display"]["rows"]:
        if row["family"] == "ili9341":
            row["buses"] = ["i80"]
    check(hwsupport.carries_ili9341(narrow, "i80") and not hwsupport.carries_ili9341(narrow, "spi"), "the ILI9341 driver is carried on a bus its row does not list")
    lines = hwsupport.differences(smaller, manifest)
    check(re.search(r"lends [1-9]\d* a borrowed init", lines[-1]), "the diff counts the boards a borrowed init lends")


def borrowed_name_removed(manifest, directory):
    """Mutation: ILI9481 taken out of a copy of board_io_select.c's fallthrough list is refused, so the ILI9481 board is blocked and no longer borrows."""
    copied = Path(directory) / "board_io"
    shutil.copytree(classifier.COMPONENT, copied, ignore=shutil.ignore_patterns("test", "__pycache__"))
    source = (copied / "board_io_select.c").read_text()
    check('"ILI9481", ' in source, "the fallthrough list no longer names ILI9481, so the mutation proves nothing")
    (copied / "board_io_select.c").write_text(source.replace('"ILI9481", ', "", 1))
    real = classifier.COMPONENT
    classifier.COMPONENT = copied
    try:
        changed = hwsupport.build(tempfile.mkdtemp(dir=directory))[0]["verdicts"]["tft_espi_setup13_ili9481_parallel"]
    finally:
        classifier.COMPONENT = real
    check(changed["borrowed"] == [] and changed["verdict"] == "blocked", f"the ILI9481 board borrows without ILI9481 in the list: {changed}")


def own_init_required(manifest, directory):
    """@req HW-166. SH1107 has a command set and a bus of its own: refused with 'own init sequence required', never lent the ILI9341 init (SH1107 is the I2C OLED gap); putting the names back in a copy of the fallthrough list makes them borrow."""
    wanted = {"m5stick_lvglkconfig": ("SH1107", "bus-i2c")}
    oracle = hwsupport.Oracle(directory, [])
    for ident, (name, issue_class) in wanted.items():
        verdict = manifest["verdicts"][ident]
        check(verdict["verdict"] == "blocked" and verdict["blocked"] == [{"node": f"controller:{name}@spi", "issue": manifest["classes"][issue_class]}], f"{ident}: {verdict}")
        check(verdict["borrowed"] == [], f"{ident} borrows an init for {name}")
        held = hwsupport.panel_node(manifest, oracle, "spi", name, "tft")
        check(held["state"] == "blocked" and held["why"] == "own init sequence required", f"{name}: {held}")
    check("controller:SSD1351@spi" not in [each["node"] for each in manifest["verdicts"]["tft_espi_setup202_ssd1351_128_esp32"]["blocked"]], "SSD1351 is still blocked on its controller")
    copied = Path(directory) / "board_io_back"
    shutil.copytree(classifier.COMPONENT, copied, ignore=shutil.ignore_patterns("test", "__pycache__"))
    source = (copied / "board_io_select.c").read_text()
    check('"RM68140", "RM68120",' in source, "the fallthrough list changed, so the mutation proves nothing")
    (copied / "board_io_select.c").write_text(source.replace('"RM68140", "RM68120",', '"SH1107", "RM68140", "RM68120",', 1))
    real = classifier.COMPONENT
    classifier.COMPONENT = copied
    try:
        changed = hwsupport.build(tempfile.mkdtemp(dir=directory))[0]["verdicts"]
    finally:
        classifier.COMPONENT = real
    check(all(changed[ident]["borrowed"] for ident in wanted), "the name does not borrow once back in the fallthrough list")


def ili9486_serial_pixels(manifest, directory):
    """@req HW-150. The ILI9486 on SPI is blocked on the 18-bit pixel issue, not lent the 16-bit ILI9341 init; without its exception the board borrows again."""
    ident, node = "tft_espi_setup11_rpi_touch_ili9486", "controller:ILI9486@spi"
    verdict = manifest["verdicts"][ident]
    check({"node": node, "issue": "display-fleet#2772"} in verdict["blocked"] and verdict["borrowed"] == [], f"{ident}: {verdict}")
    document = yaml.safe_load(hwsupport.EXCEPTIONS.read_text())
    document["exceptions"] = [each for each in document["exceptions"] if each["node"] != node]
    copy = Path(directory) / "exceptions_without.yml"
    copy.write_text(yaml.safe_dump(document))
    real = hwsupport.EXCEPTIONS
    hwsupport.EXCEPTIONS = copy
    try:
        changed = hwsupport.build(tempfile.mkdtemp(dir=directory))[0]["verdicts"][ident]
    finally:
        hwsupport.EXCEPTIONS = real
    check(changed["borrowed"] == [node], f"the board does not borrow once its exception is gone: {changed}")


def driver_only_boards(manifest, results, directory):
    """HW-155: a driver-only entry is blocked on its own class; the same entry without the flag is judged on its facts."""
    flagged = [entry for entry in hwsupport.generator.catalogue_document(hwsupport.ROOT)["boards"] if entry.get("driver_only")]
    check(flagged, "no corpus entry is driver_only, so nothing here is tested")
    oracle = hwsupport.Oracle(directory, [])
    for entry in flagged:
        ident = str(entry["id"])
        check([each["node"] for each in manifest["verdicts"][ident]["blocked"]] == ["board:driver_only"], f"{ident} is not blocked on board:driver_only")
        check([each["issue"] for each in manifest["verdicts"][ident]["blocked"]] == [manifest["classes"]["driver-only"]], f"{ident} has no issue")
        check(manifest["verdicts"][ident]["verdict"] == "blocked" and results[ident]["driver"] is False, f"{ident} is not blocked")
        plain = hwsupport.resolve_board(manifest, oracle, ident, None, {key: value for key, value in entry.items() if key != "driver_only"})
        check("board:driver_only" not in [each["node"] for each in plain["blocked"]], f"{ident} without the flag is still driver-only")


def lcd_rows_from_pinned_capability_files(directory):
    """HW-150: the LCD bus chips come from ESP-IDF's soc_caps.h at the pinned commit; a file that does not hash to its pin is refused."""
    rows = hwsupport.lcd_bus_chips()
    check(rows["dsi"] == ["ESP32-P4"] and "ESP32-S3" in rows["rgb"] and "ESP32" in rows["i80"] and "ESP32-C3" not in rows["i80"], f"lcd bus chips {rows}")
    pin = json.loads(hwsupport.SOC_CAPS.read_text())
    pin["files"]["ESP32-C3"] = "0" * 64
    old = os.environ.get("FETCHDEP_CACHE")
    os.environ["FETCHDEP_CACHE"] = directory
    try:
        hwsupport.lcd_bus_chips({**pin, "files": {"ESP32-C3": "0" * 64}})
        check(False, "a soc_caps.h that does not hash to its pin was accepted")
    except SystemExit:
        pass
    finally:
        if old is None:
            os.environ.pop("FETCHDEP_CACHE")
        else:
            os.environ["FETCHDEP_CACHE"] = old
    check(not hasattr(hwsupport, "LCD_BUS_CHIPS"), "the hand-kept LCD bus rows are back")


def a_revision_no_image_boots_is_blocked():
    """HW-208: a P4 whose revision a built image boots passes the target row; one no image boots is blocked, saying which boot."""
    manifest = {"targets": {"built_chips": ["ESP32-P4"], "chip_revisions": {"ESP32-P4": [[0, 199], [300, 399]]}}}
    rows = {revision: hwsupport.target_nodes(manifest, "ESP32-P4", revision)[0] for revision in (None, 1, 3, 5)}
    check([rows[revision]["state"] for revision in (None, 1, 3, 5)] == ["ok", "ok", "ok", "blocked"]
          and "0 to 1, 3 to 3" in rows[5]["why"], f"P4 revision rows {rows}")


def built_chips_from_both_chip_lists():
    """HW-160: the built chips are the panel images' chips (plugin/targets.json named by the CI parts), equal to the probe matrix; a panel image outside targets.json, or a chip only one list has, stops the generator."""
    targets = hwsupport.json.loads((hwsupport.ROOT / "plugin/targets.json").read_text())["targets"]
    parts = "".join(path.read_text() for path in sorted((hwsupport.ROOT / ".github/workflows-src/030-panel").glob("*.part")))
    chips = hwsupport.panel_image_chips(parts, targets)
    check(set(chips) == {"ESP32", "ESP32-C3", "ESP32-P4", "ESP32-S3"}, f"panel image chips {chips}")
    without_dsi_chip = re.sub(r"\( ?p4_image esp32p4\S*", "( class_image esp32s3-4mb", parts)
    check("ESP32-P4" not in hwsupport.panel_image_chips(without_dsi_chip, targets), "a panel matrix without the P4 build still names the P4")
    try:
        hwsupport.panel_image_chips("python3 plugin/plugc.py --target esp32h9 build x", targets)
        check(False, "an image targets.json does not name was accepted")
    except SystemExit:
        pass
    check(hwsupport.targets_section()["built_chips"] == ["ESP32", "ESP32-C3", "ESP32-P4", "ESP32-S3"], "built chips differ from the CI matrices")


def drives_follow_manifest(support):
    """SRV-95: `drives` (what lumilang-tools' ranker reads) says yes where the panel image has a driver of its own on a built chip and the chip's bus, and agrees with the boards' verdicts for each (bus, chip, controller)."""
    manifest, oracle = support.manifest, support.oracle
    yes = [("dsi", "ESP32-P4", "ST7123"), ("dsi", "ESP32-P4", "EK79007"), ("qspi", "ESP32-S3", "CO5300"), ("spi", "ESP32", "ST7789V"), ("i80", "ESP32-S3", "ILI9488"),
           ("rgb", "ESP32-S3", "ST7701S"), ("rgb", "ESP32-P4", "ST7262"), ("spi", "ESP32-C3", "GC9A01A"), ("spi", "ESP32", "GC9107"), ("spi", "ESP32", "ILI9341+ILI9342")]
    no = [("dsi", "ESP32-S3", "ST7123"), ("dsi", "ESP32-P4", "LT8912B"), ("qspi", "ESP32-S3", "RM690B0"), ("spi", "ESP32", "ILI9488"), ("rgb", "ESP32", "ST7701"), ("rgb", "ESP32-C3", "ST7701"),
          ("i80", "ESP32-C3", "ILI9341"), ("spi", "ESP32-S2", "ST7789"), ("spi", "ESP32-C6", "ST7789"), ("spi", "ESP32", ""), ("spi", "ESP32", "ST7735S+ILI9341"), ("i2c", "ESP32", "SSD1306"),
          ("spi", "ESP32-S3", "ED2208 / UC8179C")]   # HW-251: a colour e-paper, in the experimental images only
    for bus, chip, name in yes:
        check(hwsupport.drives(manifest, oracle, bus, chip, name), f"drives says no to {name} on {bus} of {chip}")
    for bus, chip, name in no:
        check(not hwsupport.drives(manifest, oracle, bus, chip, name), f"drives says yes to {name} on {bus} of {chip}")
    triples = {(each["bus"], each["chip"], each["controller"]) for each in support.results.values() if each["bus"] and each["chip"] and each["controller"]}
    for bus, chip, name in sorted(triples):
        verdict = any(each["driver"] for each in support.results.values() if (each["bus"], each["chip"], each["controller"]) == (bus, chip, name))
        check(hwsupport.drives(manifest, oracle, bus, chip, name) == verdict, f"drives differs from the verdicts of {name} on {bus} of {chip}")


def line_shares_name_their_population():
    """HW-150: the share of boards with a setup line is printed once per named population, so a figure says which one it is."""
    served = {"a": "id=a", "b": None, "c": "id=c", "d": None}
    said = hwsupport.line_shares(served, {"a", "b", "d"}, ["a", "b", "z"])
    check(said[0].startswith("catalogue = every board the install page lists: 2 of 4"), said[0])
    check(said[1].startswith("ranker corpus = ") and ": 1 of 2 " in said[1], said[1])
    check("with a diagonal" in said[2] and ": 1 of 3 " in said[2] and "2 have none" in said[2], said[2])


def panel_images_missing_say_so():
    """HW-150: parts naming no panel image stop the manifest with the cause, not with an empty built-chips list."""
    try:
        hwsupport.panel_image_chips("", {})
        check(False, "no panel image in the CI parts was accepted")
    except SystemExit as stop:
        check("030-panel" in str(stop), f"the refusal should name the directory, got {stop}")


def unlevelled_display_supply(support):
    """HW-83: a display supply with no stated level leaves the board unknown, so the page does not offer a dark glass."""
    supplies = [{"name": "epd_power", "pin": 43, "powers": "display"}]
    check([each["key"] for each in hwsupport.supply_nodes({"power_enable": supplies})] == ["supply:43"], "a display supply with no level is a fact still missing")
    check(not hwsupport.supply_nodes({"power_enable": [{**supplies[0], "level": "high"}]}), "with its level it is none")
    check(not hwsupport.supply_nodes({"power_enable": [{**supplies[0], "powers": "board"}]}), "a board rail with no level is not the glass's")
    check(not hwsupport.supply_nodes({"power_enable": [*supplies, {"name": "GPIO43", "pin": 43, "level": "high", "powers": "display"}]}),
          "a second source's level for the same GPIO is enough")
    check(hwsupport.supply_nodes({"power_enable": [*supplies, {"name": "LED", "pin": 43, "level": "high", "powers": "led"}]}),
          "a level stated for another load is not written for the display")
    check(hwsupport.supply_nodes({"power_enable": [{"pin": -1, "powers": "display"}, {"pin": -1, "level": "high", "powers": "display"}]}),
          "a level on no GPIO is none")
    check(support.results["adafruit_feather_esp32s3_tft"]["verdict"] == "supported", "the Feather's GPIO 21 supply states its level in one of two rows")
    check(support.results["seeed_ee02"]["verdict"] == "unknown", "seeed_ee02, whose GPIO 43 supply states no level, is unknown")


def hand_files_get_the_pin_checks(support):
    """HW-150: a hand-written board file goes through the pin checks of a generated entry; a planted collision or a missing role is a finding, the shipped files have none."""
    board = hwsupport.yaml.safe_load((hwsupport.ROOT / "boards" / "m5dial.yml").read_text())
    check(hwsupport.file_pin_nodes(support.oracle, board) == [], "m5dial has a pin finding")
    board["panel"]["pins"]["backlight"] = board["panel"]["pins"]["sck"]
    found = hwsupport.file_pin_nodes(support.oracle, board)
    check(len(found) == 1 and "both" in found[0]["why"], f"a pin given to two functions was not found: {found}")
    board["panel"]["pins"]["backlight"] = 200
    found = hwsupport.file_pin_nodes(support.oracle, board)
    check(len(found) == 1 and "GPIO 200" in found[0]["why"], f"a pin the chip lacks was not found: {found}")
    del board["panel"]["pins"]["dc"]
    found = hwsupport.file_pin_nodes(support.oracle, board)
    check(len(found) == 1 and "dc" in found[0]["why"], f"a missing role was not found: {found}")
    for ident, result in support.results.items():
        if (hwsupport.ROOT / "boards" / f"{ident}.yml").is_file():
            check(result["verdict"] != "unknown", f"{ident}: a shipped board file has a pin finding")


def held_level_roles(manifest, support):
    """HW-161: a touch_en and an SPI lcd_cs are held levels, not blocks; the cs waiver belongs to an expander that holds the lcd_cs, and fails without its table row."""
    verdicts = manifest["verdicts"]
    check(verdicts["waveshare_esp32_s3_touch_lcd_35"]["verdict"] == "supported", f"waveshare 3.5: {verdicts['waveshare_esp32_s3_touch_lcd_35']}")
    check(verdicts["esp32_s3_korvo_2"]["unknown"] == ["expander:address"] and verdicts["esp32_s3_korvo_2"]["blocked"] == [], f"korvo-2 waits on its address only: {verdicts['esp32_s3_korvo_2']}")
    check(all(each["node"].startswith("pmic") for each in verdicts["m5stack_core_s3"]["blocked"]), f"CoreS3's held or reset lines block it: {verdicts['m5stack_core_s3']}")
    check(verdicts["elecrow_crowpanel_hmi_70_v3"]["touch"] == "driven", "a touch_int behind the expander still blocks the touch")
    check(verdicts["tft_espi_dustin_stt7789_esp32"]["unknown"] == ["wiring:cs"], "a missing cs with no expander is no longer unknown")
    catalogue = {str(each["id"]): each for each in hwsupport.generator.catalogue_document(hwsupport.ROOT)["boards"]}

    def resolved(change):
        board = copy.deepcopy(catalogue["waveshare_esp32_s3_touch_lcd_35"])
        board["pins"].pop("cs", None)  # the shipped file says no cs; this copy holds one on the expander, as the fixture needs
        board["expanders"][0]["roles"]["lcd_cs"] = {"pin": 2}
        board["expanders"][0]["roles"].pop("touch_int")  # the copy's lcd_cs takes EXIO2, the real board's touch interrupt
        change(board)
        return support.result_of_entry(board)
    check(resolved(lambda board: None)["verdict"] == "supported", "the unchanged copy is not supported")
    on_interrupt = resolved(lambda board: board["expanders"][0]["roles"].update(touch_int={"pin": 2}))
    check(on_interrupt["verdict"] != "supported", f"an lcd_cs held on the touch_int line is supported (HW-67): {on_interrupt}")
    no_cs = resolved(lambda board: board["expanders"][0]["roles"].pop("lcd_cs"))
    check(no_cs["unknown"] == ["wiring:cs"], f"the cs waiver holds without an lcd_cs on the expander: {no_cs}")
    other_bus = resolved(lambda board: board["panel"].update(bus="qspi"))
    check(any(each["node"] == "expander:role:lcd_cs" for each in other_bus["blocked"]), f"an lcd_cs off an SPI panel is held: {other_bus}")
    waived = dict(hwsupport.generator.EXPANDER_STANDS_FOR)
    hwsupport.generator.EXPANDER_STANDS_FOR.pop("cs")
    try:
        check(resolved(lambda board: None)["verdict"] == "unknown", "without the cs row the waiver still applies, so the check cannot fail")
    finally:
        hwsupport.generator.EXPANDER_STANDS_FOR.update(waived)


def untried_options_take_the_experimental_image(support):
    """HW-207, HW-236, HW-274: a UC8179 board stating four greys and an SSD1683 glass wider than one controller drives are marked and
    offered only the experimental images; the same boards without either are not. No catalogue board states greys yet, so a copy does."""
    import boardsite
    catalogue = {str(each["id"]): each for each in hwsupport.generator.catalogue_document(hwsupport.ROOT)["boards"]}
    part = [{"path": "firmware/x/panel.bin", "offset": 0}]
    builds = [{"chipFamily": "ESP32-S3", "parts": part}, {"chipFamily": "ESP32-S3", "parts": part, "experimental": True}]
    plain, cascade = catalogue["seeed_reterminal_e1001"], catalogue["elecrow_crowpanel_epaper_579"]
    grey, narrow = copy.deepcopy(plain), copy.deepcopy(cascade)
    grey["panel"]["grey_levels"] = 4
    narrow["panel"]["width"] = hwsupport.SSD1683_SOURCES
    for entry, base, want in ((plain, plain, []), (grey, plain, ["controller:UC8179 four greys"]),
                              (narrow, narrow, []), (cascade, narrow, ["controller:SSD1683 cascade"])):
        result, stated = support.result_of_entry(entry), f"{entry['id']} {entry['panel']['width']} wide, greys {entry['panel'].get('grey_levels')}"
        check(result["experimental"] == want and result["verdict"] == support.result_of_entry(base)["verdict"], f"{stated}: {result}")
        marked, drivers = boardsite.with_untried_drivers({"id": entry["id"], "mcu": {"chip": "ESP32-S3", "flash_mb": 16}}, result)
        check(boardsite.pick_build(marked, builds) == builds[1 if want else 0], f"{stated}: offered {drivers}")
    for driver in ("UC8179 four greys", "SSD1683 cascade"):
        check(boardsite.untried_facts([driver])["comparedWith"] > 0, f"the {driver} row counts no comparison")


def untried_expanders_take_the_experimental_image(support):
    """HW-274: a board whose expander only the experimental images drive is marked so and offered only those images; the same
    board with a proven expander is not. The Waveshare 3.5 copy stands in: no corpus board with such an expander reaches a line yet."""
    import boardsite
    catalogue = {str(each["id"]): each for each in hwsupport.generator.catalogue_document(hwsupport.ROOT)["boards"]}
    names = sorted(driver_table.experimental_names())
    part = [{"path": "firmware/x/panel.bin", "offset": 0}]
    builds = [{"chipFamily": "ESP32-S3", "parts": part}, {"chipFamily": "ESP32-S3", "parts": part, "experimental": True}]
    for chip in ("MCP23017", "PCAL6416A"):
        board = copy.deepcopy(catalogue["waveshare_esp32_s3_touch_lcd_35"])
        board["expanders"][0]["chip"] = chip
        result = support.result_of_entry(board)
        check(any(name in chip.lower() for name in names), f"{chip} is not in experimental_drivers.yml")
        check(result["verdict"] == "supported" and result["experimental"] == [f"expander:{chip}"], f"{chip}: not an experimental expander node: {result}")
        marked, drivers = boardsite.with_untried_drivers({"id": board["id"], "mcu": {"chip": "ESP32-S3", "flash_mb": 16}}, result)
        check(drivers == [chip] and boardsite.pick_build(marked, builds) == builds[1], f"{chip}: the board is not offered the experimental image: {drivers}")
        check(boardsite.untried_facts(drivers)["comparedWith"] > 0, f"{chip}: its row counts no comparison")
    proven = support.result_of_entry(catalogue["waveshare_esp32_s3_touch_lcd_35"])
    marked, drivers = boardsite.with_untried_drivers({"id": "x", "mcu": {"chip": "ESP32-S3", "flash_mb": 16}}, proven)
    check(proven["experimental"] == [] and boardsite.pick_build(marked, builds) == builds[0], f"a proven expander is marked untried: {proven}")


def power_chip_rails_by_record(support):
    """HW-285: a board whose light or panel supply is a power chip's stays blocked unless its record says which rail board_io
    sets (experimental images only) or that the display needs none."""
    import boardsite
    catalogue = {str(each["id"]): each for each in hwsupport.generator.catalogue_document(hwsupport.ROOT)["boards"]}

    def resolved(rails):
        board = copy.deepcopy(catalogue["m5stack_core_s3"])
        board["pmic"].pop("display_rails", None)
        board["pmic"].update({"display_rails": rails} if rails else {})
        return support.result_of_entry(board)
    for rails in (None, "axp_of_some_other_board"):
        result = resolved(rails)
        check([each["node"] for each in result["blocked"]] == ["pmic:AXP2101"], f"a record naming {rails} is not blocked on its power chip: {result}")
    named = resolved("cores3bl")
    check(named["verdict"] == "supported" and named["experimental"] == ["pmic:AXP2101"], f"a named rail is not an experimental node: {named}")
    small = copy.deepcopy(catalogue["m5stack_core_s3"])
    small["module"]["flash_mb"] = 4
    refused = support.result_of_entry(small)
    check([each["node"] for each in refused["blocked"]] == ["pmic:AXP2101"], f"a board whose image lacks the rails driver is offered: {refused}")
    unneeded = resolved("none")
    check(unneeded["verdict"] == "supported" and unneeded["experimental"] == [], f"a display that needs no rail waits on one: {unneeded}")
    check(boardsite.untried_facts(["AXP2101"])["comparedWith"] > 0, "the AXP2101 row counts no comparison")


def wake_targets_from_pinned_files():
    """HW-173: the per-chip wake table is read from ESP-IDF's pinned soc_caps.h and rtc_io_channel.h, and the S3 and C3 pads are those power_wake_keys has used."""
    chips = {chip: hwsupport.wake_target(chip) for chip in ("ESP32-S3", "ESP32-C3", "ESP32-C6", "ESP32-P4", "ESP32")}
    deep = {chip: target["deep_pads"] for chip, target in chips.items()}
    classes = {chip: target["class_modes"] for chip, target in chips.items()}
    check(deep["ESP32-S3"] == [[0, 21]] and deep["ESP32-C3"] == [[0, 5]], f"S3 and C3 deep pads {deep['ESP32-S3']} {deep['ESP32-C3']} differ from power_wake_keys' 0-21 and 0-5")
    check(deep["ESP32-C6"] == [[0, 7]] and deep["ESP32-P4"] == [[0, 15]] and sum(last - first + 1 for first, last in deep["ESP32"]) == 18, "C6, P4 or classic deep pads")
    check([chips[chip]["level_per_pin"] for chip in ("ESP32-S3", "ESP32-C3", "ESP32-C6", "ESP32-P4")] == [False, False, True, True], "ext1 level per pin by chip")
    wake_classes_by_chip(classes)
    light = boardgen.wake_pads(chips["ESP32-S3"]["light_pads"])
    check(light >= {0, 21, 45} and not {22, 23, 24, 25} & light, f"S3 light pads {chips['ESP32-S3']['light_pads']}")


def wake_classes_by_chip(classes):
    check(classes["ESP32-S3"]["network"] == ["light"] and classes["ESP32-P4"]["network"] == [] and classes["ESP32-C3"]["touch_pad"] == [] and classes["ESP32-S3"]["touch_pad"] == ["light", "deep"],
          "network and touch-pad wake by chip")
    check(classes["ESP32-P4"]["serial"] == ["light"] and classes["ESP32"]["serial"] == [] and classes["ESP32-C6"]["ulp"] == ["light", "deep"], "serial and ULP wake by chip")
    check(all(classes_of["timer"] == ["light", "deep", "hibernate"] for classes_of in classes.values()), "the timer wakes light, deep and hibernate on every chip")


def wake_pin_refuses_wrong_hash(directory):
    """HW-173: an rtc_io_channel.h that does not hash to its pin is refused (REG-7)."""
    pin = json.loads(hwsupport.SOC_CAPS.read_text())
    pin["rtc_io_channel"]["ESP32-S3"] = "0" * 64
    old = os.environ.get("FETCHDEP_CACHE")
    os.environ["FETCHDEP_CACHE"] = directory
    try:
        hwsupport.wake_target("ESP32-S3", pin)
        check(False, "an rtc_io_channel.h that does not hash to its pin was accepted")
    except SystemExit:
        pass
    finally:
        if old is None:
            os.environ.pop("FETCHDEP_CACHE")
        else:
            os.environ["FETCHDEP_CACHE"] = old


def wake_hand_row_fills_only_gaps(directory):
    """HW-173: a hand row of wake_targets.yml never overrides a pad set the pinned files give."""
    hand = Path(directory) / "wake_targets.yml"
    hand.write_text("ESP32-S3:\n  deep_pads: [[0, 3]]\n  level_per_pin: true\n")
    kept = hwsupport.WAKE_TARGETS
    hwsupport.WAKE_TARGETS = hand
    try:
        row = hwsupport.wake_target("ESP32-S3")
    finally:
        hwsupport.WAKE_TARGETS = kept
    check(row["deep_pads"] == [[0, 21]] and row["level_per_pin"] is False, f"a hand row overrode what the pinned files say: {row['deep_pads']}")


def wake_numbers_read_like_the_compiler():
    text = "#define A 0x10ULL\n#define B (A | BIT3)\n#define C ((1U<<SOC_GPIO_PIN_COUNT) - 1)\n#define SOC_GPIO_PIN_COUNT 4\n#define D system()\n"
    check(hwsupport.define_number(text, "B") == 0x18 and hwsupport.define_number(text, "C") == 15, "define_number reads literals, BITn and other defines")
    check(hwsupport.define_number(text, "D") is None and hwsupport.define_number(text, "E") is None, "define_number refuses what is not a number")


def wake_files_and_header(support, directory):
    """HW-173: every curated wake block passes the rules against its real chip; a board without one is listed as taking the old rule; the generated header compiles against the core and says what the table says."""
    listed = []
    for path in sorted((hwsupport.ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text()) or {}
        target = hwsupport.wake_target_for(board) if board.get("id") else None
        if not target:
            continue
        lines = hwsupport.wake_report_lines(board, target)
        if board.get("wake"):
            check(not any("PROBLEM" in line for line in lines), f"{board['id']}: {lines}")
        else:
            listed += lines
    check(any(line.startswith("dis03024h: no wake: block") for line in listed), f"a board without wake: is not listed: {listed[:2]}")
    nm = yaml.safe_load((hwsupport.ROOT / "boards/nm-epd-420.yml").read_text())
    said = "\n".join(hwsupport.wake_report_lines(nm, hwsupport.wake_target_for(nm)))
    check("step (gpio, GPIO 45)" in said and "deep rule 2: GPIO 45 is no deep-sleep wake pad of this chip; the pads that work are 0-21" in said, f"NM-EPD-420's USER key is not named as no deep-wake key: {said}")
    check((hwsupport.ROOT / "panel/main/target_wake.h").read_text() == hwsupport.wake_header_text(), "panel/main/target_wake.h differs from the pinned files: run hwsupport.py wake-header")
    wake_header_compiles_and_reads(directory)


def wake_header_compiles_and_reads(directory):
    """The committed header compiles for each built chip against wake_source.h, and the S3's row reads as its table."""
    program = Path(directory) / "target.c"
    program.write_text('#include <stdio.h>\n#include "target_wake.h"\nint main(void) { printf("%llx %llx %d %x %x", (unsigned long long) TARGET_WAKE.deep_gpio_mask, '
                       '(unsigned long long) TARGET_WAKE.light_gpio_mask >> 40, TARGET_WAKE.level_per_pin, TARGET_WAKE.class_mode_mask[WAKE_CLASS_TIMER], TARGET_WAKE.class_mode_mask[WAKE_CLASS_NETWORK]); return 0; }\n')
    said = {}
    for chip in ("ESP32", "ESP32S3", "ESP32C3", "ESP32P4"):
        built = subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", f"-DCONFIG_IDF_TARGET_{chip}=1", "-o", str(Path(directory) / "target"), str(program),
                                "-I", str(hwsupport.ROOT / "panel/main")], capture_output=True, text=True)
        check(built.returncode == 0, f"target_wake.h does not compile for {chip}: {built.stderr[-300:]}")
        if built.returncode == 0:
            said[chip] = subprocess.run([str(Path(directory) / "target")], capture_output=True, text=True, check=True).stdout
    check(said.get("ESP32S3") == "3fffff 1ff 0 1c 4", f"the S3 table reads {said.get('ESP32S3')}, not 0-21 deep pads, pads 40-48 valid, shared level, timer in light/deep/hibernate, network in light")
    check(said.get("ESP32C3", "").startswith("3f "), f"the C3 table reads {said.get('ESP32C3')}, not deep pads 0-5")
    refused = subprocess.run(["cc", "-fsyntax-only", "-I", str(hwsupport.ROOT / "panel/main"), str(program)], capture_output=True, text=True)
    check(refused.returncode != 0 and "no wake table" in refused.stderr, "a target with no table does not stop the build")


def untried_expanders_marked(support):
    """A board is marked for the experimental image by its expander exactly when that expander's kind is one only those images
    carry (components/board_io/experimental_drivers.yml), it holds a screen line and the setup line can carry it. @req HW-274"""
    results = support.results
    marked = {ident for ident, result in results.items() if any(key.startswith("expander:") for key in result.get("experimental", []))}
    needing = {ident for ident, _, entry in hwsupport.load_boards() if entry
               and any(hwsupport.untried_expander(support.oracle, str(expander.get("chip", ""))) for expander, _ in hwsupport.generator.screen_expanders(entry))}
    unresolved = {ident for ident, result in results.items()   # no display bus, or an expander the line cannot carry yet: a blocked or unknown node instead
                  if result["bus"] not in hwsupport.LINE_BUSES or any(str(each["node"] if isinstance(each, dict) else each).startswith("expander:")
                         for each in [*result["blocked"], *result["unknown"], *result["touch_blocked"]])}
    check(marked <= needing, f"boards marked experimental by an expander the proven images carry: {sorted(marked - needing)}")
    check(needing - unresolved <= marked, f"boards needing an untried expander left unmarked: {sorted(needing - unresolved - marked)}")


def main():
    with tempfile.TemporaryDirectory() as directory:
        manifest, results = hwsupport.build(tempfile.mkdtemp(dir=directory))
        generated_not_committed(manifest, tempfile.mkdtemp(dir=directory))
        rows_equal_tables(manifest, tempfile.mkdtemp(dir=directory))
        classifier_agrees_with_tokens(manifest, results, tempfile.mkdtemp(dir=directory))
        growth(manifest, directory)
        exceptions_need_issues(manifest)
        pilot_boards(manifest)
        held_level_roles(manifest, hwsupport.support())
        untried_options_take_the_experimental_image(hwsupport.support())
        untried_expanders_take_the_experimental_image(hwsupport.support())
        power_chip_rails_by_record(hwsupport.support())
        borrowed_boards(manifest, directory)
        borrowed_name_removed(manifest, directory)
        own_init_required(manifest, directory)
        ili9486_serial_pixels(manifest, directory)
        driver_only_boards(manifest, results, tempfile.mkdtemp(dir=directory))
        line_shares_name_their_population()
        lcd_rows_from_pinned_capability_files(tempfile.mkdtemp(dir=directory))
        hand_files_get_the_pin_checks(hwsupport.support())
        unlevelled_display_supply(hwsupport.support())
        built_chips_from_both_chip_lists()
        a_revision_no_image_boots_is_blocked()
        panel_images_missing_say_so()
        drives_follow_manifest(hwsupport.support())
        untried_expanders_marked(hwsupport.support())
        wake_targets_from_pinned_files()
        wake_pin_refuses_wrong_hash(tempfile.mkdtemp(dir=directory))
        wake_hand_row_fills_only_gaps(tempfile.mkdtemp(dir=directory))
        wake_numbers_read_like_the_compiler()
        wake_files_and_header(hwsupport.support(), tempfile.mkdtemp(dir=directory))
    if fails:
        print(f"{len(fails)} problem(s):")
        for each in fails:
            print("  -", each)
        return 1
    print("hwsupport ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
