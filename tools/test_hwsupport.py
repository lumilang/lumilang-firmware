#!/usr/bin/env python3
# @req HW-150 @req HW-151 @req HW-155 @req HW-160 @req HW-161 @req CI-42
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
    check(git("ls-files", "--", name).stdout.strip() == "", f"{name} is committed")
    check(git("check-ignore", "-q", "--", name).returncode == 0, f"{name} is not git-ignored")
    target = Path(directory) / "manifest.json"
    done = subprocess.run([sys.executable, str(Path(hwsupport.__file__)), "generate", str(target)], capture_output=True, text=True)
    check(done.returncode == 0 and target.read_text() == hwsupport.text_of(manifest), f"hwsupport.py generate differs from build(): {done.stderr[-200:]}")
    readers = [path for path in git("grep", "-l", "--fixed-strings", name, "--", "tools", ".github", "boards", "plugin", "panel", "lumilang").stdout.split()
               if path not in ("tools/hwsupport.py", "tools/test_hwsupport.py")]
    check(readers == [], f"{readers} read {name}; they call hwsupport.build() instead")


def first_match(tokens, name):
    """board_io_select.c's rule restated: the first row with a token the name contains, case blind."""
    return next((family for row_tokens, family in tokens if any(token.lower() in name.lower() for token in row_tokens)), "unknown")


def rows_equal_tables(manifest, directory):
    """HW-150: each driver, switch, touch, expander and RGB row has a code row and the reverse, asked of the compiled code."""
    switches = set(driver_table.kconfig_switches()) - {"BOARD_IO_BUS_QSPI"}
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
    check(verdicts["ad35_s3"]["unknown"] == ["size:pixels", "expander:wiring"], "ad35_s3 does not list its missing size and its four-pin expander backlight")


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


def built_chips_from_both_chip_lists():
    """HW-160: the built chips are the panel images' chips (plugin/targets.json named by the CI parts), equal to the probe matrix; a panel image outside targets.json, or a chip only one list has, stops the generator."""
    targets = hwsupport.json.loads((hwsupport.ROOT / "plugin/targets.json").read_text())["targets"]
    parts = "".join(path.read_text() for path in sorted((hwsupport.ROOT / ".github/workflows-src/030-panel").glob("*.part")))
    chips = hwsupport.panel_image_chips(parts, targets)
    check(set(chips) == {"ESP32", "ESP32-C3", "ESP32-P4", "ESP32-S3"}, f"panel image chips {chips}")
    without_dsi_chip = parts.replace("--target esp32p4 build", "--target esp32s3 build")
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
           ("rgb", "ESP32-S3", "ST7701S"), ("rgb", "ESP32-P4", "ST7262"), ("spi", "ESP32-C3", "GC9A01A"), ("spi", "ESP32", "GC9107"), ("spi", "ESP32", "ILI9341+ILI9342"), ("spi", "ESP32-S3", "ED2208 / UC8179C")]
    no = [("dsi", "ESP32-S3", "ST7123"), ("dsi", "ESP32-P4", "LT8912B"), ("qspi", "ESP32-S3", "RM690B0"), ("spi", "ESP32", "ILI9488"), ("rgb", "ESP32", "ST7701"), ("rgb", "ESP32-C3", "ST7701"),
          ("i80", "ESP32-C3", "ILI9341"), ("spi", "ESP32-S2", "ST7789"), ("spi", "ESP32-C6", "ST7789"), ("spi", "ESP32", ""), ("spi", "ESP32", "ST7735S+ILI9341"), ("i2c", "ESP32", "SSD1306")]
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
    check([each["node"] for each in verdicts["m5stack_core_s3"]["blocked"]] == ["pmic:AXP2101"], f"CoreS3's touch_en is no block, its PMIC backlight is: {verdicts['m5stack_core_s3']}")
    check(verdicts["elecrow_crowpanel_hmi_70_v3"]["touch"] == "driven", "a touch_int behind the expander still blocks the touch")
    check(verdicts["tft_espi_dustin_stt7789_esp32"]["unknown"] == ["wiring:cs"], "a missing cs with no expander is no longer unknown")
    catalogue = {str(each["id"]): each for each in hwsupport.generator.catalogue_document(hwsupport.ROOT)["boards"]}

    def resolved(change):
        board = copy.deepcopy(catalogue["waveshare_esp32_s3_touch_lcd_35"])
        change(board)
        return support.result_of_entry(board)
    check(resolved(lambda board: None)["verdict"] == "supported", "the unchanged copy is not supported")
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
        borrowed_boards(manifest, directory)
        borrowed_name_removed(manifest, directory)
        own_init_required(manifest, directory)
        ili9486_serial_pixels(manifest, directory)
        driver_only_boards(manifest, results, tempfile.mkdtemp(dir=directory))
        line_shares_name_their_population()
        lcd_rows_from_pinned_capability_files(tempfile.mkdtemp(dir=directory))
        hand_files_get_the_pin_checks(hwsupport.support())
        built_chips_from_both_chip_lists()
        panel_images_missing_say_so()
        drives_follow_manifest(hwsupport.support())
    if fails:
        print(f"{len(fails)} problem(s):")
        for each in fails:
            print("  -", each)
        return 1
    print("hwsupport ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
