#!/usr/bin/env python3
"""
@req HW-74 @req HW-155 @req HW-161 @req HW-67 @req DEV-69

tools/experimental_boards.py: the board files it generates are a pure function of the catalogue, the same physical board is one
file from the best source, a hand-written file is never replaced, and every file gives a setup line the page can send.

    python3 tools/test_experimental_boards.py
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import experimental_boards as generator  # noqa: E402
import hwsupport  # noqa: E402
import boardsite  # noqa: E402
sys.path.insert(0, str(ROOT / "tools" / "harvest_boards"))
import store  # noqa: E402

failures = []
SUPPORT = hwsupport.support()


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


def put_corpus(root, entries):
    store.write_corpus(root / "boards" / "reference", store.corpus_files({"schema": 2, "boards": entries}))


def tree(root, entries, hand=None):
    put_corpus(root, entries)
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
        offered, _ = generator.plan(SUPPORT, root)
        check("three listings are one board", len(offered) == 1, list(offered))
        board = next(iter(offered.values()))
        check("from LovyanGFX before TFT_eSPI and the rest", board["id"] == "acme_lovyan", board["id"])
        check("the others are named", sorted(board["also_listed_as"]) == ["acme_other", "acme_tft"], board.get("also_listed_as"))
        check("and a differing pin is recorded", any(other["id"] == "acme_other" and "backlight" in other["roles"] for other in board["disagrees"]),
              board.get("disagrees"))


def test_listings_that_disagree_on_the_touch_chip_select_are_not_offered():
    """A touch chip select one revision has where another has the touch chip's output would be two outputs on one line."""
    pins = {"sck": 14, "mosi": 13, "miso": 12, "cs": 15, "dc": 2, "rst": 8, "backlight": 7}
    over = {"aliases": ["ACME3248"], "conflict": True, "conflict_on": ["pins.miso", "touch.cs"]}
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("acme_v2", "https://example.org/a", pins=pins, touch={"controller": "XPT2046", "bus": "spi", "cs": 33}, **over),
                    entry("acme_v22", "https://example.org/b", pins=dict(pins, miso=33), touch={"controller": "XPT2046", "bus": "spi", "cs": 12}, **over)])
        offered, left_out = generator.plan(SUPPORT, root)
    check("neither revision is offered", not offered, str(sorted(offered)))
    check("each says why", [item["why"] for item in left_out] == ["the sources disagree on the touch chip select, a line the panel drives"] * 2,
          str([item["why"] for item in left_out]))


def test_an_i2c_touch_part_put_on_spi_is_not_offered():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("acme_touch", "https://example.org/a", touch={"controller": "FT6206", "bus": "spi", "cs": 21})])
        offered, left_out = generator.plan(SUPPORT, root)
    check("an I2C touch chip on SPI is not offered, never turned into an XPT2046",
          not offered and [item["why"] for item in left_out] == ["the source puts the FT6206 touch chip, an I2C part, on SPI"], str(left_out))


def test_a_cut_id_is_never_a_bare_chip_name():
    check("tft_espi_setup204_esp32_touchdown is esp32_touchdown, not the chip name esp32",
          generator.panel_id("tft_espi_setup204_esp32_touchdown", set()) == "esp32_touchdown",
          generator.panel_id("tft_espi_setup204_esp32_touchdown", set()))


def test_only_a_whole_consistent_pin_map_is_generated():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        good = entry("good", "https://example.org/g")
        tree(root, [good,
                    entry("no_size", "https://example.org/a", panel={"bus": "spi", "controller": "ST7789"}),
                    entry("no_driver", "https://example.org/b", panel={"width": 1, "height": 1, "bus": "spi", "controller": "XYZ123"}),
                    entry("rgb", "https://example.org/c", panel={"width": 1, "height": 1, "bus": "rgb", "controller": "ST7701"}),
                    entry("twice", "https://example.org/d", pins={"sck": 12, "mosi": 12, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 7}),
                    entry("flash_pin", "https://example.org/e", pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 30}),
                    entry("no_cs", "https://example.org/f", pins={"sck": 12, "mosi": 11, "dc": 9, "rst": 8, "backlight": 7})])
        offered, left_out = generator.plan(SUPPORT, root)
        check("the whole one is generated", list(offered) == ["good"], list(offered))
        why = {item["id"]: item["why"] for item in left_out}
        check("each of the others says why", sorted(why) == ["flash_pin", "no_cs", "no_driver", "no_size", "rgb", "twice"]
              and all(why.values()), why)


def planned(entries):
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, entries)
        offered, left_out = generator.plan(SUPPORT, root)
        return offered, {item["id"]: item["why"] for item in left_out}


def line_of(record):
    return boardsite.board_setup(boardsite.read_board_text(generator.render(record)), unverified_ok=True)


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
          "bus=qspi" in line_of(offered["amoled"]) and "sig=47,21,48,40,39,45,-1,-1 " in line_of(offered["amoled"]) + " ", line_of(offered["amoled"]))
    check("a stated reset and backlight travel", "sig=47,21,48,40,39,45,4,1 " in line_of(offered["lcd"]) + " ", line_of(offered["lcd"]))
    check("a controller with no QSPI driver says so", "own init sequence required" in why.get("no_driver", ""), why)
    check("a missing data line and a data list that is not io0-io3 are refused", "io2" in why.get("no_io2", "") and "differ" in why.get("odd_data", ""), why)


def test_a_power_rail_reaches_the_line_only_on_its_makers_pins():
    """HW-285: `pmic.display_rails` becomes `part=` beside the clock's, only where the touch pair is the chip's maker's pair."""
    def board(ident, sda, scl, rails):
        return entry(ident, f"https://example.org/{ident}", module={"flash_mb": 32}, panel={"width": 410, "height": 502, "bus": "qspi", "controller": "CO5300"},
                     pins={**QSPI_PINS, "cs": 45 if ident == "rail" else 38}, pmic={"chip": "AXP2101", "display_rails": rails},
                     touch={"controller": "FT3168", "bus": "i2c", "sda": sda, "scl": scl}, rtc={"chip": "PCF85063A", "addr": "0x51"},
                     i2c=[{"name": "main", "sda": sda, "scl": scl}])
    offered, why = planned([board("rail", 15, 14, "ws206pwr"), board("elsewhere", 17, 18, "ws206pwr")])
    line = line_of(offered["rail"]) if "rail" in offered else ""
    check("the rail and the clock are one part= word", line.split(" part=")[-1].split(" ")[0] == "pcf85063:touch:0x51:-,ws206pwr:touch:0x34:-", (line, why))
    check("another touch pair is refused and says why", "sda 15 scl 14" in why.get("elsewhere", ""), why)
    offered, why = planned([board("unset", 15, 14, "other_rail")])
    check("a rail the firmware does not set leaves the board out", not offered and "rail other_rail, which the firmware does not set" in why.get("unset", ""), (list(offered), why))
    small = board("small", 15, 14, "ws206pwr") | {"module": {"flash_mb": 4}}
    other_chip = board("other_chip", 15, 14, "ws206pwr") | {"mcu": "ESP32-C3"}
    images = {each["id"]: generator.rails_of(each, each["touch"])[1] for each in (board("rail", 15, 14, "ws206pwr"), small, other_chip)}
    check("a board whose image lacks the driver is refused and says which image", images["rail"] is None
          and "esp32s3-4mb image" in str(images["small"]) and "esp32c3-4mb image" in str(images["other_chip"]), images)
    offered, why = planned([small])
    check("and is not offered", not offered and "does not carry" in why.get("small", ""), (list(offered), why))


def test_a_relay_with_a_pin_and_a_level_reaches_the_line():
    """HW-172: `other` relayN entries with a GPIO and an active level become `out=relay:G:L`; one sharing the display's pin, one with no level and one off the chip's range stay out."""
    parts = [{"name": "relay1", "pin": 33, "active": "high"}, {"name": "relay2", "pin": 7, "active": "low"},
             {"name": "relay3", "pin": 34}, {"name": "relay4", "pin": 60, "active": "high"}, {"name": "fan", "pin": 35, "active": "high"}]
    offered, why = planned([entry("relays", "https://example.org/r", other=parts)])
    line = line_of(offered["relays"])
    check("only the relay with a pin and a level is carried", line.endswith(" out=relay:33:1"), (line, why))


def test_a_clock_chip_on_the_touch_pair_reaches_the_line():
    """DEV-43: a PCF85063A or PCF8563 the touch bus lists, or on a board that states that one I2C bus alone, becomes `part=`; one on
    another bus, a chip the panel does not read and a board without I2C touch carry none."""
    touch = {"controller": "GT911", "bus": "i2c", "sda": 17, "scl": 18}
    pair = {"name": "main", "sda": 17, "scl": 18}
    clock = {"chip": "PCF85063A", "addr": "0x51"}
    def own(chip_select, **over):   # a chip select of its own, so no two are one board
        return {"pins": {**entry("pins", "").get("pins"), "cs": chip_select}, **over}
    offered, why = planned([
        entry("listed", "https://example.org/l", **own(1, touch=touch, rtc=clock,
              i2c=[{**pair, "devices": [{"chip": "PCF85063A", "addr": "0x51"}]}, {"name": "other", "sda": 4, "scl": 5}])),
        entry("one_bus", "https://example.org/o", **own(2, touch=touch, rtc={"chip": "PCF8563", "addr": ["0x51"]}, i2c=[pair])),
        entry("elsewhere", "https://example.org/e", **own(3, touch=touch, rtc=clock, i2c=[pair, {"name": "sensors", "sda": 4, "scl": 5}])),
        entry("unread", "https://example.org/u", **own(14, touch=touch, rtc={"chip": "DS3231", "addr": "0x68"}, i2c=[pair])),
        entry("no_touch", "https://example.org/n", **own(15, rtc=clock, i2c=[pair]))])
    check("all five are generated", sorted(offered) == ["elsewhere", "listed", "no_touch", "one_bus", "unread"], (list(offered), why))
    check("a listed PCF85063A reaches the line", line_of(offered["listed"]).endswith(" part=pcf85063:touch:0x51:-"), line_of(offered["listed"]))
    check("a PCF8563 on the one bus, its one address a list, reaches the line", line_of(offered["one_bus"]).endswith(" part=pcf8563:touch:0x51:-"), line_of(offered["one_bus"]))
    check("a clock on another bus, one the panel does not read and one without touch carry none",
          not any("part=" in line_of(offered[ident]) for ident in ("elsewhere", "unread", "no_touch")))


def test_a_charger_status_pin_reaches_the_battery_sense_field():
    """PWR-14, HW-183: a catalogue entry's charger status and external-power pins become the board file's battery facts, with the
    document citing each, and `bsense=` on the line; an entry that states neither carries none."""
    cited = {"vendor:https://example.org/schematic.pdf": {"battery.charging": "page", "battery.external": "page", "licence": "facts only"}}
    battery = {"charging": {"pin": 40, "level": "low"}, "external": {"pin": 14, "level": "high"}}
    pins = {"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8}
    offered, why = planned([entry("charger", "https://example.org/c", battery=battery, provenance=cited),
                            entry("status_only", "https://example.org/s", battery={"charging": {"pin": 4, "level": "low"}}, pins={**pins, "backlight": 6}),
                            entry("plain", "https://example.org/p", pins={**pins, "backlight": 5})])
    text = generator.render(offered["charger"])
    check("the facts are written with their source", "  charging: {pin: 40, level: low}   # https://example.org/schematic.pdf" in text, text)
    check("the line carries both pins", " bsense=40:0,14:1 " in line_of(offered["charger"]) + " ", (line_of(offered["charger"]), why))
    check("a status pin alone travels alone", " bsense=4:0 " in line_of(offered["status_only"]) + " ", line_of(offered["status_only"]))
    check("no pin, no bsense", "bsense=" not in line_of(offered["plain"]), line_of(offered["plain"]))


def test_a_light_sensor_with_its_circuit_reaches_the_line():
    """DEV-69: a cited light sensor reaches `light=` with its kind, resistors and the supply that powers it; one without its
    kind or resistor, or on a pin the display holds, stays off the line."""
    divider = {"name": "light", "kind": "photoresistor", "pin": 34, "load_ohms": 1000000, "pull_up_ohms": 1000000}
    switched = {"name": "light", "kind": "phototransistor", "pin": 3, "load_ohms": 10000}
    supply = [{"name": "SENSOR_POWER", "pin": 21, "level": "low", "powers": "led,light"}]
    cases = {"divider": [divider], "switched": [switched], "kindless": [{"name": "light", "pin": 34, "load_ohms": 10000}],
             "loadless": [{"name": "light", "kind": "phototransistor", "pin": 34}], "on_dc": [{**divider, "pin": 9}]}
    lines = {}
    for ident, sensors in cases.items():   # one tree each: the same pin map would be one board
        offered, why = planned([entry(ident, f"https://example.org/{ident}", sensors=sensors, **({"power_enable": supply} if ident == "switched" else {}))])
        lines[ident] = line_of(offered[ident]) if ident in offered else str(why)
    check("a divider reaches the line with both resistors", lines["divider"].endswith(" light=34,2,1000000,1000000,-1,-1"), lines["divider"])
    check("a switched sensor carries its supply", lines["switched"].endswith(" light=3,1,10000,-1,21,0"), lines["switched"])
    check("without its kind, its resistor or a free pin a sensor stays off the line",
          not any("light=" in lines[ident] for ident in ("kindless", "loadless", "on_dc")), lines)


def test_the_light_driver_is_on_exactly_where_a_board_carries_one():
    """DEV-69: CONFIG_PANEL_SENSOR_ADC_LIGHT is on in an image class only when a hand-written or experimental board of it carries `light=`."""
    import test_boards
    import boardgen
    import yaml
    offered, _ = generator.plan(SUPPORT, ROOT)
    needed = {generator.image_class_of(record) for record in offered.values() if record.get("light")}
    needed |= {board["mcu"]["image_class"] for board in (yaml.safe_load(path.read_text()) for path in sorted((ROOT / "boards").glob("*.yml")))
               if not boardgen.is_inert(board) and boardgen.light_fields(board)}
    check("the Sunton 2.8 inch board carries its photoresistor, also where another listing of it is kept",
          any(record.get("light") and "esp32_2432s028r" in [record["catalogue_id"], *record.get("also_listed_as", [])] for record in offered.values()))
    for image in test_boards.json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]:
        on = test_boards.class_switch(image, "CONFIG_PANEL_SENSOR_ADC_LIGHT")
        check(f"image class {image}: the light driver is {'on' if image in needed else 'off'}", on == (image in needed), sorted(needed))


KNOB_LEFT_OUT = {"esp32c3", "esp32p4"}   # one board each has an encoder; its image carries no knob, for the size


def test_the_knob_driver_is_on_where_a_board_has_one_and_off_for_the_other_chips():
    """HW-42: CONFIG_PANEL_KNOB is on in each image class a hand-written or experimental board with an encoder runs, and off for a chip that has none or is in KNOB_LEFT_OUT."""
    import test_boards
    import boardgen
    import yaml
    offered, _ = generator.plan(SUPPORT, ROOT)
    needed = {generator.image_class_of(record) for record in offered.values() if record.get("knob")}
    needed |= {board["mcu"]["image_class"] for board in (yaml.safe_load(path.read_text()) for path in sorted((ROOT / "boards").glob("*.yml")))
               if boardgen.knob_fields(board)}
    needed = {image for image in needed if image.split("-")[0] not in KNOB_LEFT_OUT}
    chips = {image.split("-")[0] for image in needed}
    for image in test_boards.json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]:
        on = test_boards.class_switch(image, "CONFIG_PANEL_KNOB")
        check(f"image class {image}: the knob driver is {'on' if on else 'off'}", image not in needed if not on else image.split("-")[0] in chips, sorted(needed))


RGB_TIMING = {"pclk_hz": 16000000, "hsync_pulse_width": 4, "hsync_back_porch": 8, "hsync_front_porch": 8, "vsync_pulse_width": 4,
              "vsync_back_porch": 8, "vsync_front_porch": 8, "hsync_idle_low": True, "vsync_idle_low": False, "pclk_active_neg": True}
RGB_PINS = {"de": 40, "vsync": 41, "hsync": 39, "pclk": 42, "backlight": 2, "data": [1, *range(3, 18)]}   # R0-R4 1, 3-6; G0-G5 7-12; B0-B4 13-17
RGB_PANEL = {"width": 800, "height": 480, "bus": "rgb", "controller": "ST7262"}


def rgb(ident, **over):
    fields = {"panel": RGB_PANEL, "pins": RGB_PINS, "timing": RGB_TIMING, "data_order": "R0-R4,G0-G5,B0-B4"} | over
    return entry(ident, f"https://example.org/{ident}", **fields)


def test_an_rgb_board_is_generated_only_with_its_timing():
    """HW-74: an RGB panel's timing is its driver, so it travels whole, its data lines in esp_lcd's B, G, R order."""
    init = {**RGB_PINS, "init_spi": {"cs": 38, "sck": 45, "mosi": 48}}
    offered, why = planned([rgb("tcon"), rgb("slower", timing={**RGB_TIMING, "pclk_hz": 12000000}),
                            rgb("st7701", panel={**RGB_PANEL, "controller": "ST7701"}, pins=init),
                            rgb("no_init", panel={**RGB_PANEL, "controller": "ST7701"}),
                            rgb("no_polarity", timing={key: value for key, value in RGB_TIMING.items() if key != "vsync_idle_low"}),
                            rgb("no_porch", timing={key: value for key, value in RGB_TIMING.items() if key != "hsync_back_porch"}),
                            rgb("idles_high", timing={**RGB_TIMING, "pclk_idle_high": True}),
                            rgb("unlabelled", data_order=None), rgb("classic", mcu="ESP32"),
                            rgb("expander", expanders=[{"name": "CH422G", "chip": "CH422G", "roles": {"backlight": {"pin": 2}}}])])
    check("the stated ones are generated, and another pixel clock is another board", sorted(offered) == ["slower", "st7701", "tcon"],
          (list(offered), why))
    line = line_of(offered["tcon"])
    check("the line carries the timing, sync levels and pclk edge", " rgb=16000000,4,8,8,4,8,8,9 " in line, line)
    check("data is B0-B4, G0-G5, R0-R4", "data=13,14,15,16,17,7,8,9,10,11,12,1,3,4,5,6 " in line, line)
    check("an ST7701 carries its init bus", "ispi=38,45,48" in line_of(offered["st7701"]), line_of(offered["st7701"]))
    check("each gap says why", "init" in why.get("no_init", "") and "vsync_idle_low" in why.get("no_polarity", "")
          and "hsync_back_porch" in why.get("no_porch", "") and "idles high" in why.get("idles_high", "")
          and "labelled" in why.get("unlabelled", "") and "no rgb LCD peripheral" in why.get("classic", "")
          and "expander" in why.get("expander", ""), why)


def test_a_dsi_board_is_generated_with_its_link_and_coprocessor():
    """HW-74, HW-69, HW-88: a DSI panel needs its link and PHY LDO; a P4's coprocessor pins and a stated supply travel."""
    link = {"data_lanes": 2, "lane_bitrate_mbps": 750, "phy_ldo": {"channel": 3, "mv": 2500}}
    timing = {key: RGB_TIMING[key] for key in generator.TIMING} | {"pclk_hz": 60000000}
    sdio = {"chip": "ESP32-C6", "clk": 18, "cmd": 19, "d0": 14, "d1": 15, "d2": 16, "d3": 17, "reset": 54}
    dsi = {"width": 800, "height": 1280, "bus": "mipi_dsi", "controller": "JD9365", "init": "jd9365_type1_init_operations"}
    common = {"mcu": "ESP32-P4", "panel": dsi, "pins": {"rst": 27, "backlight": 23}, "timing": timing}
    offered, why = planned([entry("p4", "https://example.org/a", **common, mipi_dsi=link, coprocessor=sdio,
                                  power_enable=[{"name": "LCD_BK_POWER", "pin": 29, "level": "low", "powers": "display"}]),
                            entry("no_ldo", "https://example.org/b", **common, mipi_dsi={**link, "phy_ldo": {}}),
                            entry("s3", "https://example.org/c", **{**common, "mcu": "ESP32-S3"}, mipi_dsi=link)])
    check("the whole one is generated", list(offered) == ["p4"], (list(offered), why))
    line = line_of(offered["p4"])
    check("the line carries the DPI timing and the link", " bus=dsi " in line and " rgb=60000000,4,8,8,4,8,8,0 " in line
          and " dsi=2,750,3,2500" in line, line)
    check("and the supply and the coprocessor's pins", " pwr=29:0" in line and line.endswith(" sdio=18,19,14,15,16,17,54"), line)
    check("the init source is named", "init_source: jd9365_type1_init_operations" in generator.render(offered["p4"]))
    check("no PHY LDO or no DSI peripheral says why", "PHY LDO" in why.get("no_ldo", "") and "dsi LCD peripheral" in why.get("s3", ""), why)


def test_an_expander_the_panel_drives_is_written_and_another_says_why():
    """HW-74, HW-67: display and touch lines on a CH422G travel as the line's exp= fields; an SPI reset may go unstated."""
    touch = {"controller": "GT911", "bus": "i2c", "sda": 47, "scl": 48}
    held = {"backlight": {"pin": 2, "active": "high"}, "lcd_rst": {"pin": 3}, "touch_rst": {"pin": 1}}
    bus = [{"name": "touch_bus", "sda": 47, "scl": 48}]
    no_backlight = {key: pin for key, pin in RGB_PINS.items() if key != "backlight"}
    offered, why = planned([
        rgb("ch422g", pins=no_backlight, touch=touch, i2c=bus, expanders=[{"chip": "CH422G", "bus": "touch_bus", "roles": held}]),
        rgb("ch32", pins=no_backlight, touch=touch, i2c=bus, expanders=[{"chip": "CH32V003", "bus": "touch_bus", "roles": held}]),
        rgb("unaddressed", pins=no_backlight, touch=touch, i2c=bus, expanders=[{"chip": "TCA9554", "bus": "touch_bus", "roles": held}]),
        entry("spi_no_reset", "https://example.org/r", pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "backlight": 7})])
    check("the CH422G board and the SPI board without a reset are generated", sorted(offered) == ["ch422g", "spi_no_reset"], (list(offered), why))
    line = line_of(offered["ch422g"])
    check("the expander's chip, bus and roles reach the line", " exp=CH422G " in line and " expbus=47,48 " in line
          and " expio=2,3,-1,1,-1,-1,-1 " in line and " sig=40,41,39,42,-1," in line, line)
    check("the unstated SPI reset is none", " sig=12,11,13,10,9,-1,7 " in line_of(offered["spi_no_reset"]) + " ", line_of(offered["spi_no_reset"]))
    check("an expander the panel has no driver for, or no address, says why", "CH32V003" in why.get("ch32", "")
          and "address" in why.get("unaddressed", ""), why)


def test_a_held_level_role_is_a_hold_and_moves_nothing_else():
    """HW-161, HW-67: touch_en and an SPI lcd_cs are exhold= entries, bl_en is the backlight, lcd_cs beside the init bus is its chip select, touch_int adds no field and nothing may drive its line."""
    bus = [{"name": "touch_bus", "sda": 8, "scl": 7}]
    def on(chip, roles, *, cs=True, backlight=True):
        pins = {"sck": 12, "mosi": 11, "miso": 13, "dc": 9} | ({"cs": 10} if cs else {}) | ({"backlight": 7} if backlight else {})
        return {"i2c": bus, "pins": pins, "expanders": [{"chip": chip, "bus": "touch_bus", "addr": "0x20",
                                                      "roles": {role: {"pin": pin, **extra} for role, (pin, extra) in roles.items()}}]}
    offered, why = planned([
        entry("cs_held", "https://example.org/a", **on("PCA9554", {"lcd_cs": (2, {}), "lcd_rst": (1, {}), "touch_int": (5, {}), "touch_en": (4, {})}, cs=False)),
        entry("bare_cs", "https://example.org/b", pins={"sck": 12, "mosi": 11, "miso": 13, "dc": 9, "backlight": 7}),
        entry("bl_en", "https://example.org/c", **on("TCA9554", {"bl_en": (1, {})}, backlight=False)),
        entry("same_pin", "https://example.org/d", **on("TCA9554", {"lcd_en": (3, {}), "touch_en": (3, {})})),
        entry("two_levels", "https://example.org/e", **on("TCA9554", {"lcd_en": (3, {}), "touch_en": (3, {"active": "low"})})),
        entry("low_enable", "https://example.org/f", **on("TCA9554", {"touch_enable": (6, {"active": "low"})})),
        entry("no_address", "https://example.org/g", **on("CH422G", {"touch_en": (6, {})})),
        rgb("rgb_reset_on_interrupt", i2c=bus, expanders=[{"chip": "TCA9554", "bus": "touch_bus", "addr": "0x20",
                                                          "roles": {"touch_rst": {"pin": 2}, "touch_int": {"pin": 2}}}]),
        rgb("rgb_interrupt_apart", i2c=bus, expanders=[{"chip": "TCA9554", "bus": "touch_bus", "addr": "0x20",
                                                       "roles": {"touch_rst": {"pin": 1}, "touch_int": {"pin": 2}}}]),
        entry("reset_on_interrupt", "https://example.org/i", **on("TCA9554", {"touch_rst": (2, {}), "touch_int": (2, {})})),
        rgb("cs_without_init", i2c=bus, expanders=[{"chip": "TCA9554", "bus": "touch_bus", "addr": "0x20", "roles": {"lcd_cs": {"pin": 1}}}]),
        rgb("init_cs", panel={**RGB_PANEL, "controller": "ST7701"}, i2c=bus,
            expanders=[{"chip": "TCA9554", "bus": "touch_bus", "addr": "0x20", "roles": {"lcd_cs": {"pin": 1}, "lcd_init_sck": {"pin": 2}, "lcd_init_mosi": {"pin": 3}}}])])
    def lines(name):
        return line_of(offered[name]) if name in offered else f"(refused: {why.get(name)})"
    line = lines("cs_held")
    check("an SPI lcd_cs and a touch_en are held, the panel's cs is none, touch_int adds no field",
          "exhold=0x20:2:0,0x20:4:1" in line and " sig=12,11,13,-1,9,-1,7 " in line and "tirq" not in line, (line, why))
    check("without an expander the same pins are refused for the cs", "bare_cs" not in offered and "cs" in why.get("bare_cs", ""), why)
    check("bl_en is the backlight", " expio=1,-1," in lines("bl_en") and "exhold" not in lines("bl_en"), lines("bl_en"))
    check("a hold on a pin the power role already drives at that level is dropped", "exhold" not in lines("same_pin"), why)
    check("at another level the SPI file is left without the expander", " exp=" not in lines("two_levels"), lines("two_levels"))
    check("a stated low enable is held low", "exhold=0x20:6:0" in lines("low_enable"), why)
    check("a chip with no address cannot hold", " exp=" not in lines("no_address"), lines("no_address"))
    check("a hold or a reset on the touch_int line is refused, the line stays an input",
          "touch_int" in why.get("rgb_reset_on_interrupt", "") and " exp=" not in lines("reset_on_interrupt")
          and " expio=-1,-1,-1,1,-1,-1,-1 " in lines("rgb_interrupt_apart"), (why, lines("reset_on_interrupt"), lines("rgb_interrupt_apart")))
    check("an RGB lcd_cs without the init bus has no field", "lcd_cs" in why.get("cs_without_init", ""), why)
    check("lcd_cs beside the init clock and data is the init chip select", " expio=-1,-1,-1,-1,1,2,3 " in lines("init_cs"), lines("init_cs"))


def test_a_rotary_encoder_reaches_the_line():
    """HW-42: the contacts of an entry's encoder travel as knob= with the changes a click, 4 unless the entry says another, and its
    press as the one key; a contact on a display pin, or only one stated, adds nothing."""
    def encoder(a, b, **more):
        return [{"name": "ENCODER_A", "pin": a, **more}, {"name": "ENCODER_B", "pin": b}, {"name": "ENCODER_PRESS", "pin": 41, "active": "low"}]
    offered, why = planned([entry("dial", "https://example.org/a", buttons=encoder(45, 42)),
                            entry("half_steps", "https://example.org/b", buttons=encoder(45, 42, edges_per_click=2), pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 6}),
                            entry("clash", "https://example.org/c", buttons=encoder(12, 42), pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 5}),
                            entry("one", "https://example.org/d", buttons=encoder(45, 42)[:1], pins={"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8, "backlight": 4})])
    lines = {name: line_of(record).split() for name, record in offered.items()}
    check("the contacts and the press reach the line", {"knob=45,42,4", "keys=41"} <= set(lines.get("dial", [])), lines.get("dial") or why)
    check("the entry's own count of changes", "knob=45,42,2" in lines.get("half_steps", []), lines.get("half_steps") or why)
    for name in ("clash", "one"):
        check(f"{name}: no knob, and no key", name in lines and not any(word.startswith(("knob=", "keys=")) for word in lines[name]), lines.get(name) or why)


def test_a_uart_coprocessor_reaches_the_line_and_its_reset_is_held():
    """DEV-70: a COBS UART co-processor's tx and rx travel as colink=, the expander line holding it in reset is held high, another
    rate adds nothing, and an expander holding only that line is not the screen's."""
    link = {"chip": "RP2040", "transport": "uart", "framing": "cobs", "baud": 115200, "tx": 19, "rx": 20}
    bus = [{"name": "touch_bus", "sda": 8, "scl": 7}]
    held = {"chip": "PCA9554", "bus": "touch_bus", "addr": "0x20", "roles": {"lcd_rst": {"pin": 1}, "coprocessor_rst": {"pin": 4}}}
    pins = {"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "backlight": 7}
    offered, why = planned([entry("linked", "https://example.org/a", pins=pins, coprocessor=link, i2c=bus, expanders=[held]),
                            entry("other_rate", "https://example.org/b", coprocessor={**link, "baud": 9600}),
                            entry("reset_only", "https://example.org/c", pins={**pins, "rst": 8, "backlight": 6}, i2c=bus, expanders=[{**held, "roles": {"coprocessor_rst": {"pin": 4}}}])])
    line = line_of(offered["linked"]) if "linked" in offered else f"(refused: {why.get('linked')})"
    check("the link's pins and the held reset reach the line", "colink=19,20" in line.split() and "exhold=0x20:4:1" in line, line)
    check("another rate adds no colink", "other_rate" in offered and "colink" not in line_of(offered["other_rate"]), why)
    check("an expander holding only the reset is not the screen's", "reset_only" in offered and " exp=" not in line_of(offered["reset_only"]), why)


def test_a_revision_three_chip_takes_the_rev3_class():
    """HW-208: a rev 3 P4 is generated with the image built for rev 3, a rev 1 one with the P4's own."""
    link = {"data_lanes": 2, "lane_bitrate_mbps": 750, "phy_ldo": {"channel": 3, "mv": 2500}}
    timing = {key: RGB_TIMING[key] for key in generator.TIMING}
    dsi = {"width": 800, "height": 1280, "bus": "mipi_dsi", "controller": "JD9365"}
    common = {"mcu": "ESP32-P4", "panel": dsi, "pins": {"rst": 27, "backlight": 23}, "timing": timing, "mipi_dsi": link}
    offered, why = planned([entry("rev1", "https://example.org/a", **common, module={"flash_mb": 16}),
                            entry("rev3", "https://example.org/b", **common, module={"flash_mb": 16, "chip_revision": 3})])
    both = sorted(offered) == ["rev1", "rev3"]
    check("both are generated", both, (list(offered), why))
    check("rev 3 takes esp32p4-rev3 and states its revision, rev 1 esp32p4", both
          and [generator.image_class_of(offered[ident]) for ident in ("rev1", "rev3")] == ["esp32p4", "esp32p4-rev3"]
          and "chip_revision: 3" in generator.render(offered["rev3"]) and "chip_revision" not in generator.render(offered["rev1"]), offered)


def test_ili9488_is_generated_on_spi_and_on_i80():
    """HW-283: over SPI it is sent 18-bit pixels, so it is offered there too; an ILI9486 on SPI stays refused."""
    parallel = {"sck": 0, "wr": 12, "rd": 11, "dc": 9, "cs": 10, "rst": 8, "backlight": 7, "data": [1, 2, 3, 4, 5, 6, 13, 14]}
    offered, why = planned([entry("serial", "https://example.org/a", panel={"width": 320, "height": 480, "bus": "spi", "controller": "ILI9488"}),
                            entry("parallel", "https://example.org/b", panel={"width": 320, "height": 480, "bus": "i80", "controller": "ILI9488"}, pins=parallel)])
    check("SPI is generated", "serial" in offered, why)
    check("i80 is generated", "parallel" in offered, why)


def test_a_driver_only_board_is_left_out_whatever_its_pin_map():
    """HW-155: a board with no panel makes no board file, so no setup line and no candidate."""
    offered, why = planned([entry("whole", "https://example.org/a"), entry("driver", "https://example.org/b", driver_only=True)])
    check("the driver board is left out with its reason and the whole one is generated", list(offered) == ["whole"] and "driver_only" in why.get("driver", ""), (list(offered), why))


def test_a_cascaded_ssd1683_pair_stays_refused():
    """HW-74: the panel drives one SSD1683 window, so a glass split over two is left out with why."""
    epaper = {"width": 400, "height": 300, "bus": "spi", "controller": "SSD1683"}
    offered, why = planned([entry("single", "https://example.org/a", panel=epaper),
                            entry("pair", "https://example.org/b", panel={**epaper, "width": 792, "controller": "SSD1683x2"})])
    check("the pair is left out with the cascade reason", "pair" not in offered and "cascaded" in why.get("pair", ""), why)
    check("one SSD1683 is generated", "single" in offered, why)


def test_gpio_16_17_stay_free_unless_the_module_uses_them():
    """HW-74: the esp32 image enables no PSRAM, so only a module that wires GPIO 16/17 to PSRAM or flash reserves them;
    an S3 keeps 33-37 only for stated octal PSRAM (HW-94)."""
    pins = {"sck": 18, "mosi": 23, "miso": 19, "cs": 5, "dc": 16, "rst": 17, "backlight": 32}
    psram_bus_pins = {"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 36, "rst": 8, "backlight": 7}
    offered, why = planned([entry("plain", "https://example.org/a", mcu="ESP32", pins=pins),
                            entry("states_psram", "https://example.org/b", mcu="ESP32", pins=pins, module={"psram": True}),
                            entry("wrover_kit", "https://example.org/c", mcu="ESP32", pins=pins),
                            entry("named", "https://example.org/d", mcu="ESP32", pins=pins, board="Acme ESP32-PICO-D4 board"),
                            entry("octal_s3", "https://example.org/e", mcu="ESP32-S3", pins=psram_bus_pins, module={"psram": True, "psram_type": "octal"}),
                            entry("quad_s3", "https://example.org/f", mcu="ESP32-S3", pins=psram_bus_pins, module={"psram": True, "psram_type": "quad"})])
    check("a plain ESP32 takes 16 and 17, a quad S3 takes 36", sorted(offered) == ["plain", "quad_s3"], (list(offered), why))
    check("the quad S3 names the quad class", generator.image_class_of(offered["quad_s3"]) == "esp32s3-4mb-quad", offered["quad_s3"])
    check("PSRAM, WROVER and PICO-D4 keep them reserved", all("on GPIO 1" in why.get(name, "") for name in ("states_psram", "wrover_kit", "named")), why)
    check("an S3 keeps GPIO 33-37 for its octal PSRAM", "GPIO 36" in why.get("octal_s3", ""), why)


def test_the_flash_a_source_states_is_written_with_that_source():
    """HW-54: module.flash_mb, else a part number in the names, goes into mcu: with where it came from; no source, no line."""
    def on(dc):
        return {"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": dc, "rst": 8, "backlight": 7}
    offered, _ = planned([entry("stated", "https://example.org/a", module={"flash_mb": 8}, pins=on(1)),
                          entry("named", "https://example.org/b", aliases=["ESP32-S3-WROOM-1-N16R8"], pins=on(2)),
                          entry("silent", "https://example.org/c", pins=on(4))])
    mcu = {ident: boardsite.read_board_text(generator.render(record))["mcu"] for ident, record in offered.items()}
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
    classic = {"mcu": "ESP32", "pins": {"sck": 18, "mosi": 23, "miso": 19, "cs": 5, "dc": 2, "rst": 4, "backlight": 15}}
    offered, why = planned([entry("placed", "https://example.org/p", panel=dict(small, offset=[26, 1], invert=True, rgb_order="bgr"),
                                  touch={"controller": "STMPE610", "bus": "spi", "cs": 14}, **classic),
                            entry("unplaced", "https://example.org/u", panel=small)])
    check("an ST7735 with no stated offset is left out", list(offered) == ["placed"] and "RAM" in why.get("unplaced", ""), why)
    line = line_of(offered["placed"]).split()
    check("its offset, inversion and colour order reach the line", {"gap=26,1", "invert=1", "bgr=1"} <= set(line), line)
    check("an SPI touch keeps its own name", {"tctrl=STMPE610", "tcs=14"} <= set(line), line)


def test_an_epaper_panel_needs_no_backlight_pin():
    """HW-74: the support manifest takes an e-paper panel without a backlight; an LCD without one stays out."""
    epaper = {"width": 800, "height": 480, "bus": "spi", "controller": "UC8179", "tech": "epaper"}
    bare = {"sck": 12, "mosi": 11, "miso": 13, "cs": 10, "dc": 9, "rst": 8}
    offered, why = planned([entry("paper", "https://example.org/p", panel=epaper, pins=bare), entry("lcd", "https://example.org/l", pins=bare)])
    check("an e-paper entry with no backlight is generated and its line says none", list(offered) == ["paper"] and " sig=12,11,13,10,9,8,-1 " in line_of(offered["paper"]) + " ", (list(offered), why))
    check("an LCD with no backlight pin is still left out", "backlight" in why.get("lcd", ""), why)


def test_a_touch_part_the_image_cannot_open_stays_off_the_line():
    """HW-151: only an image that sets CONFIG_BOARD_IO_TOUCH_SPI (ESP32, ESP32-S3) opens an SPI touch part, so on a P4 the display is generated and the line carries no touch."""
    offered, _ = planned([entry("spi_touch", "https://example.org/t", mcu="ESP32-P4", touch={"controller": "XPT2046", "bus": "spi", "cs": 14})])
    line = line_of(offered["spi_touch"]).split()
    check("the display is generated and no touch field is", "ctrl=ST7789" in line and not [word for word in line if word.startswith(("tctrl=", "tcs="))], line)
    check("the file says why", "the panel image cannot open it" in generator.render(offered["spi_touch"]), generator.render(offered["spi_touch"]))


def test_a_touch_part_on_its_own_spi_pins_is_on_the_line_whole():
    """HW-40: the touch's own clock, data out and data in reach the line with any display bus; one left unstated keeps the touch off it."""
    own = {"controller": "XPT2046", "bus": "spi", "cs": 38, "sck": 4, "mosi": 5, "miso": 6, "separate_spi_bus": True}
    half = {key: pin for key, pin in own.items() if key != "miso"}
    offered, _ = planned([entry("own", "https://example.org/o", touch=own), entry("half", "https://example.org/h", touch=half),
                          entry("shared", "https://example.org/s", touch={"controller": "XPT2046", "bus": "spi", "cs": 38, "sck": 12, "mosi": 11, "miso": 13})])
    check("the own bus is on the line", {"tctrl=XPT2046", "tcs=38", "tsck=4", "tmosi=5", "tmiso=6"} <= set(line_of(offered["own"]).split()), line_of(offered["own"]))
    check("a half stated one is not", "tsck=" not in line_of(offered["half"]) and "tcs=" not in line_of(offered["half"]), line_of(offered["half"]))
    again = {"controller": "XPT2046", "bus": "spi", "cs": 38, "sck": 12, "mosi": 11, "miso": 13}
    fields = boardsite.touch_setup(again, lambda value: value if isinstance(value, int) else -1, str, (12, 11))
    check("nor does a hand-written file that states the display's pins again", "tcs=38" in fields and "tsck=12" not in fields, fields)
    check("the display's bus names no bus of its own", "tcs=38" in line_of(offered["shared"]) and "tsck=" not in line_of(offered["shared"]), line_of(offered["shared"]))


def test_an_epaper_without_psram_is_not_offered():
    """HW-276: the panel keeps an e-paper's picture in PSRAM, so an image (or a board) without it offers no install, and says why."""
    def held(image, chip, technology="epaper", **mcu):
        return boardsite.epaper_without_psram({"epaper": technology == "epaper"}, {"mcu": {"chip": chip, **mcu}}, {"chipFamily": chip, "class": image})
    check("an ESP32 and an ESP32-C3 image has none", held("esp32-4mb", "ESP32") and held("esp32c3-4mb", "ESP32-C3") and held("esp32-4mb-exp", "ESP32", psram_mb=8))
    check("an S3 image with PSRAM draws it", not held("esp32s3-4mb", "ESP32-S3") and not held("esp32s3-4mb-quad", "ESP32-S3", psram_mb=2))
    check("the quad image on a board without PSRAM does not", held("esp32s3-4mb-quad", "ESP32-S3", psram_mb=0) and held("esp32s3-4mb-quad", "ESP32-S3", psram_mb="none"))
    check("a colour display keeps no picture there", not held("esp32c3-4mb", "ESP32-C3", technology="lcd"))
    builds = [{"chipFamily": "ESP32-C3", "class": "esp32c3-4mb", "parts": []}]
    pins = {"sck": 8, "mosi": 10, "cs": 3, "dc": 5, "rst": 2, "busy": 4}
    board = {"id": "paper", "name": "Paper", "mcu": {"chip": "ESP32-C3", "flash_mb": 4},
             "panel": {"interface": "spi", "controller": "UC8179", "width": 800, "height": 480, "technology": "epaper", "pins": pins, **pins}}
    with tempfile.TemporaryDirectory() as scratch:
        listed, _ = boardsite.install_entry(board, builds, [], Path(scratch), "1", SUPPORT)
    check("the list names the reason", listed["status"] == "unsupported" and "PSRAM" in listed["why"], listed)


def test_an_id_with_a_hand_written_file_is_left_out():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("mine", "https://example.org/m"), entry("theirs", "https://example.org/t")],
             {"mine.yml": "id: mine\nname: Mine\n"})
        offered, left_out = generator.plan(SUPPORT, root)
        check("an id with a board file is left out", "mine" not in offered and any(item["id"] == "mine" for item in left_out))
        check("and the hand-written file is as it was", (root / "boards" / "mine.yml").read_text() == "id: mine\nname: Mine\n")


def test_another_panel_on_one_driver_board_is_not_a_twin():
    """HW-74: a hand-written board with the same pins and glass is listed once; the same pins under another panel are another board."""
    hand = ("id: mine\npanel:\n  interface: spi\n  controller: ST7789\n  width: 240\n  height: 320\n  pins:\n"
            "    sck: 12\n    mosi: 11\n    miso: 13\n    cs: 10\n    dc: 9\n    rst: 8\n    backlight: 7\n")
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("again", "https://example.org/a"), entry("taller", "https://example.org/t",
                    panel={"width": 240, "height": 280, "bus": "spi", "controller": "ST7789"})], {"mine.yml": hand})
        offered, left_out = generator.plan(SUPPORT, root)
        check("the same pins and glass as a board on file are left out", "again" not in offered and any(item["id"] == "again" for item in left_out))
        check("the same pins under other glass are generated", "taller" in offered, list(offered))


def test_the_catalogue_gives_the_same_bytes_and_a_dropped_entry_goes():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("a", "https://example.org/a"), entry("b", "https://example.org/b",
                    pins={"sck": 1, "mosi": 2, "miso": 3, "cs": 4, "dc": 5, "rst": 6, "backlight": 7})])
        first = generator.board_files(generator.plan(SUPPORT, root)[0])
        second = generator.board_files(generator.plan(SUPPORT, root)[0])
        check("deterministic", first == second and [name for name, _ in first] == ["a.yml", "b.yml"], [name for name, _ in first])
        check("the artifact is the same set", [board["id"] for board in generator.catalogue(SUPPORT, root)["boards"]] == ["a", "b"])
        put_corpus(root, store.load_corpus(root / "boards" / "reference")["boards"][:1])
        check("a board the catalogue no longer yields is gone", [name for name, _ in generator.board_files(generator.plan(SUPPORT, root)[0])] == ["a.yml"])


def test_a_borrowed_controller_is_offered_and_flagged_in_the_catalogue():
    """@req HW-162. A board whose one named controller borrows the ILI9341 init is generated, and only its catalogue item says so."""
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        lent = entry("lent", "https://example.org/lent", panel={"width": 480, "height": 320, "bus": "spi", "controller": "HX8357"},
                     pins={"sck": 1, "mosi": 2, "miso": 3, "cs": 4, "dc": 5, "rst": 6, "backlight": 7})
        tree(root, [entry("own", "https://example.org/own"), lent])
        flags = {board["id"]: board["borrowed"] for board in generator.catalogue(SUPPORT, root)["boards"]}
        check("the borrowed board is generated and flagged, the other is generated and not", flags == {"lent": True, "own": False}, flags)


def test_a_published_board_keeps_its_id_for_a_better_source():
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        tree(root, [entry("acme_old", "https://example.org/x"), entry("acme_new", "https://github.com/acme-rd/board/blob/x/board.yaml")])
        (root / generator.PUBLISHED_IDS).write_text("acme_old\n")
        offered, _ = generator.plan(SUPPORT, root)
        check("the vendor's own listing ranks first", generator.source_rank(entry("acme_new", "https://github.com/acme-rd/b")) == 0)
        check("yet the published id keeps the board and names the new one", list(offered) == ["acme_old"]
              and offered["acme_old"]["also_listed_as"] == ["acme_new"], {key: value.get("also_listed_as") for key, value in offered.items()})
        (root / generator.PUBLISHED_IDS).unlink()
        check("without it the better listing takes the id", list(generator.plan(SUPPORT, root)[0]) == ["acme_new"])


def test_every_generated_board_gives_a_line_the_page_sends():
    offered, _ = generator.plan(SUPPORT, ROOT)
    files = generator.board_files(offered)
    check("there are experimental boards", len(files) > 20, len(files))
    tracked = subprocess.run(["git", "ls-files", "--recurse-submodules", "--", "boards/experimental"], cwd=ROOT, capture_output=True, text=True, check=True).stdout.split()
    check("no generated board file is in git (CI-42)", tracked == [], tracked)
    hand = {path.stem for path in (ROOT / "boards").glob("*.yml")}
    ids = []
    for name, text in files:
        board = boardsite.read_board_text(text)
        line = boardsite.board_setup(board, unverified_ok=True)
        ids.append(board["id"])
        ok = line and line.startswith("id=" + board["id"] + " ") and len(line.encode()) <= 511 and len(board["id"]) <= 31
        check(f"{name}: a line of at most 511 bytes under a 31-character id", ok, line)
        check(f"{name}: experimental, unverified, sourced",
              board.get("experimental") is True and board["panel"]["unverified"] is True and board["mcu"]["unverified"] is True
              and str(board.get("source", "")).startswith("http"), board.get("source"))
    check("ids are unique and none is a hand-written board's", len(set(ids)) == len(ids) and not set(ids) & hand)
    check("every published id is still a board", generator.published_ids(ROOT) <= set(ids), sorted(generator.published_ids(ROOT) - set(ids)))
    catalogue = generator.catalogue(SUPPORT)
    check("the artifact is versioned and holds a line per board", catalogue["format"] == "board-catalogue" and catalogue["v"] == 1
          and len(catalogue["boards"]) == len(files) and all(board["setup"] and board["source"] for board in catalogue["boards"]))


def test_display_facts_reach_the_file_the_catalogue_and_the_listing():
    """HW-109: a catalogue entry's facts are written beside their sources, a twin fills what the kept one lacks, a derived shape stays out of the setup line."""
    panel = {"width": 240, "height": 320, "bus": "spi", "controller": "ST7789"}
    stated = {"diagonal_inch": 2.4, "diagonal_inch_source": "name", "shape": "rect", "shape_source": "computed", "tech": "tft", "tech_source": "spec"}
    offered, _ = planned([entry("with_facts", "https://github.com/lovyan03/LovyanGFX/blob/x/all.hpp", panel={**panel, **stated}, aliases=["ACME2432"]),
                          entry("bare", "https://example.org/b", aliases=["ACME2432"])])
    record = offered["with_facts"]
    text = generator.render(record)
    board = boardsite.read_board_text(text)
    check("the diagonal and its source sit at the top of the file, the rest in the panel", board["diagonal_inch"] == 2.4
          and board["diagonal_inch_source"] == "name" and board["panel"]["tech"] == "tft" and board["panel"]["shape_source"] == "computed", text)
    check("a derived rectangle is not in the setup line", "shape=" not in line_of(record), line_of(record))
    disc = {**stated, "shape": "round", "shape_source": "name"}
    offered_round, _ = planned([entry("disc", "https://example.org/c", panel={**panel, "width": 240, "height": 240, "controller": "GC9A01", **disc})])
    check("a derived round shape is in the setup line", "shape=round" in line_of(offered_round["disc"]), line_of(offered_round["disc"]))
    entry_listed = boardsite.pick_entry(board)
    check("the listing carries inch, shape, tech and how each was reached", (entry_listed["inch"], entry_listed["tech"]) == (2.4, "tft")
          and entry_listed["factsSource"] == {"inch": "name", "shape": "computed", "tech": "spec"}, entry_listed)
    twin, _ = planned([entry("bare", "https://github.com/lovyan03/LovyanGFX/blob/x/all.hpp", aliases=["ACME2432"]),
                       entry("with_facts", "https://example.org/b", panel={**panel, **stated}, aliases=["ACME2432"])])
    check("a twin's facts fill what the kept listing lacks", twin["bare"]["facts"].get("tech") == "tft", twin["bare"]["facts"])
    _, left_out = generator.plan(SUPPORT, ROOT)
    check("a left-out entry lists its facts, None where undeclared", all(set(generator.FACT_KEYS) <= set(item) for item in left_out))


def main():
    for test in (test_one_physical_board_is_one_file_from_the_best_source,
                 test_only_a_whole_consistent_pin_map_is_generated,
               test_a_qspi_board_with_a_driver_is_generated, test_an_rgb_board_is_generated_only_with_its_timing,
               test_a_dsi_board_is_generated_with_its_link_and_coprocessor, test_ili9488_is_generated_on_spi_and_on_i80, test_a_driver_only_board_is_left_out_whatever_its_pin_map,
               test_an_expander_the_panel_drives_is_written_and_another_says_why, test_a_held_level_role_is_a_hold_and_moves_nothing_else,
               test_a_uart_coprocessor_reaches_the_line_and_its_reset_is_held,
               test_a_revision_three_chip_takes_the_rev3_class,
               test_gpio_16_17_stay_free_unless_the_module_uses_them,
               test_the_flash_a_source_states_is_written_with_that_source, test_two_long_ids_cut_to_one_word_stay_two_boards,
               test_windowed_glass_is_generated_only_with_its_offset, test_a_touch_part_the_image_cannot_open_stays_off_the_line,
               test_a_touch_part_on_its_own_spi_pins_is_on_the_line_whole, test_an_epaper_panel_needs_no_backlight_pin,
               test_display_facts_reach_the_file_the_catalogue_and_the_listing,
               test_a_power_rail_reaches_the_line_only_on_its_makers_pins,
               test_a_relay_with_a_pin_and_a_level_reaches_the_line, test_a_clock_chip_on_the_touch_pair_reaches_the_line,
               test_a_charger_status_pin_reaches_the_battery_sense_field,
               test_a_light_sensor_with_its_circuit_reaches_the_line, test_the_light_driver_is_on_exactly_where_a_board_carries_one,
               test_a_rotary_encoder_reaches_the_line, test_the_knob_driver_is_on_where_a_board_has_one_and_off_for_the_other_chips,
               test_an_epaper_without_psram_is_not_offered, test_an_id_with_a_hand_written_file_is_left_out, test_another_panel_on_one_driver_board_is_not_a_twin,
               test_the_catalogue_gives_the_same_bytes_and_a_dropped_entry_goes,
               test_a_borrowed_controller_is_offered_and_flagged_in_the_catalogue, test_listings_that_disagree_on_the_touch_chip_select_are_not_offered, test_an_i2c_touch_part_put_on_spi_is_not_offered, test_a_cut_id_is_never_a_bare_chip_name, test_a_published_board_keeps_its_id_for_a_better_source, test_every_generated_board_gives_a_line_the_page_sends):
        print(test.__name__)
        test()
    print(f"\n{'FAILED: ' + str(len(failures)) if failures else 'ok'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
