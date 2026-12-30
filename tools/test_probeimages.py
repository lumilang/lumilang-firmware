#!/usr/bin/env python3
# @req HW-276
"""Tests for tools/probeimages.py: the committed exceptions balance the tree, and each planted slip is caught: a part switched on in the probe
alone, a driver an image loses, an exception nothing needs, a setup key the panel lacks, a clock of the probe's own. Host only."""
import copy
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import probeimages  # noqa: E402

fails = []


def check(ok, what):
    if not ok:
        fails.append(what)


def judged(state, exceptions):
    return probeimages.judge(probeimages.differences(state), exceptions, sorted(state["images"]))


def with_value(state, image, name, value):
    changed = copy.deepcopy(state)
    changed["images"][image]["values"][name] = value
    return changed


def test_images(state, exceptions):
    check({"esp32-4mb", "esp32s3", "esp32s3-4mb-quad", "esp32p4-rev3", "esp32s3-exp"} <= set(state["images"]), "a published image is not compared")
    lost = judged(with_value(state, "esp32s3", "BOARD_IO_DRIVER_ST7789", "n"), exceptions)
    check(len(lost) == 1 and "BOARD_IO_DRIVER_ST7789" in lost[0] and "esp32s3 " in lost[0], f"a display driver one image loses is not the one problem: {lost}")
    lost = judged(with_value(state, "esp32-4mb", "BOARD_IO_TOUCH_SPI", "n"), exceptions)
    check(len(lost) == 1 and "BOARD_IO_TOUCH_SPI" in lost[0], f"the SPI touch driver the ESP32 image loses is not caught: {lost}")
    lost = judged(with_value(state, "esp32s3", "BOARD_IO_BUS_QSPI", "n"), exceptions)
    check(any("BOARD_IO_DRIVER_CO5300" in each for each in lost), "a driver switched off through what it depends on is not caught")
    gained = judged(with_value(state, "esp32c3-4mb", "BOARD_IO_TOUCH_SPI", "y"), exceptions)
    check(len(gained) == 1 and "P-01" in gained[0] and "remove it" in gained[0], f"an exception whose difference is gone passes: {gained}")
    no_psram = judged(with_value(state, "esp32s3", "SPIRAM", "n"), exceptions)
    check(any("memory:epaper-frame" in each for each in no_psram), "an image that loses PSRAM keeps its e-paper support")
    served = copy.deepcopy(state)
    served["images"]["esp32s3-4mb"]["psram_modes"] = ["oct", "none"]
    check(any("memory:epaper-frame" in each for each in judged(served, exceptions)), "an image that also serves boards without PSRAM is passed over")
    partly = judged(with_value(state, "esp32s3-4mb", "BOARD_IO_DRIVER_SSD1677", "y"), exceptions)
    check(len(partly) == 1 and "P-05" in partly[0], f"an exception for `proven` stays whole after one image is fixed: {partly}")
    restarted = judged(with_value(state, "esp32s3", "LCD_RGB_RESTART_IN_VSYNC", "y"), exceptions)
    check(len(restarted) == 1 and "P-10" in restarted[0], f"the rgb restart is not compared per image: {restarted}")


def test_sources(state, exceptions):
    unknown = dict(state, fields=state["fields"] - {"expup"})
    check(any("key:expup" in each for each in judged(unknown, exceptions)), "a map key the panel does not read passes")
    keyless = dict(state, fields=state["fields"] - {"tsck"})
    check(any("touch-bus:own-spi-pins" in each for each in judged(keyless, exceptions)), "a touch bus the probe reads and the setup line cannot name passes")
    slowed = dict(state, probe=state["probe"].replace("BOARD_IO_SPI_PCLK_HZ", "10000000").replace("BOARD_IO_I80_PCLK_HZ", "10000000"))
    check(all(any(key in each for each in judged(slowed, exceptions)) for key in ("clock:spi", "clock:i80")), "an SPI or i80 clock of the probe's own passes")
    said = dict(slowed, probe=slowed["probe"] + probeimages.without_comments("\n/* as board_io_screen_open(x) does; .pclk_hz = BOARD_IO_SPI_PCLK_HZ */"))
    check(any("clock:spi" in each for each in judged(said, exceptions)), "a comment counts as code")
    own = dict(state, probe=state["probe"].replace("BOARD_IO_QSPI_PCLK_HZ", "20000000"))
    check(any("clock:qspi" in each for each in judged(own, exceptions)), "a clock of the probe's own passes")
    driven = dict(state, probe=state["probe"].replace("board_io_pad_default(", "pad_default("))
    check(any("drive:display" in each for each in judged(driven, exceptions)), "a drive strength of the probe's own passes")
    timed = dict(state, probe=state["probe"].replace("pl_rgb_timing(", "map_timing("))
    check(any("P-09" in each for each in judged(timed, exceptions)), "the rgb timing stays an exception once the probe has none of its own")
    tested = dict(state, probe=state["probe"] + "\nboard_io_buzzer_start(1);")
    check(any("BOARD_IO_BUZZER" in each for each in judged(tested, exceptions)), "a part the probe starts to test is not compared")
    closed = dict(state, panel=state["panel"].replace("board_io_dsi_open", ""))
    check(any("bus:dsi" in each for each in judged(closed, exceptions)), "a display bus the panel stops opening passes")


def test_exceptions(state, exceptions):
    for index, entry in enumerate(exceptions):
        rest = exceptions[:index] + exceptions[index + 1:]
        check(judged(state, rest), f"{entry['id']} left out passes")
        check(entry["person"] == "nothing" or judged(state, [*rest, {**entry, "issue": ""}]), f"{entry['id']} without its issue passes")
        check(judged(state, [*rest, {**entry, "person": ""}]), f"{entry['id']} without what the person meets passes")
    check(judged(state, [*exceptions, {"id": "P-99", "keys": ["switch:NONE"], "images": "all", "issue": "lumilang-firmware#1", "why": "x", "person": "x"}]),
          "an exception for nothing passes")


def test_kconfig():
    text = 'config A\n    bool "a"\n    default y\n\nconfig B\n    bool "b"\n    depends on A\n    default n\n'
    defaults = probeimages.kconfig_defaults(text)
    check(probeimages.switched_on(defaults, {"B": "y"}) == {"A", "B"} and not probeimages.switched_on(defaults, {"A": "n", "B": "y"}), "Kconfig defaults or depends are misread")
    try:
        probeimages.kconfig_defaults('config C\n    int "c"\n    default 3\n')
    except SystemExit:
        return
    fails.append("a switch the reader does not understand is passed over in silence")


def main():
    state, exceptions = probeimages.gather(), probeimages.load_exceptions()
    check(not judged(state, exceptions), f"the committed tree is not balanced: {judged(state, exceptions)}")
    test_images(state, exceptions)
    test_sources(state, exceptions)
    test_exceptions(state, exceptions)
    test_kconfig()
    for failure in fails:
        print("test_probeimages:", failure)
    if not fails:
        print("test_probeimages ok")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
