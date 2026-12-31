#!/usr/bin/env python3
# @req HW-285
"""A board whose display needs a power chip rail is offered only the experimental image that carries the driver, and no other image carries it.
Reads this repository alone (targets.json and the panel's fragments), not the board catalogue."""
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import driver_table  # noqa: E402
import experimental_boards as generator  # noqa: E402

SWITCH = "BOARD_IO_PMIC_PANEL"


def board(chip="ESP32-S3", rail="ws206pwr", **module):
    sda, scl = generator.PMIC_RAILS[rail]
    return {"id": "planted", "mcu": chip, "module": module, "pmic": {"chip": "AXP2101", "display_rails": rail},
            "touch": {"bus": "i2c", "sda": sda, "scl": scl}}


def rail(entry):
    return generator.rails_of(entry, entry["touch"])


def main():
    failures = []

    def check(what, held, seen=""):
        if not held:
            failures.append(what)
            print(f"FAIL {what}: {seen}")
    carrying = driver_table.switches_of_some_images().get(SWITCH, set())
    check("the driver is in the 16 MB S3 image alone", carrying == {"esp32s3"}, carrying)
    check("no list for every image names it", f"CONFIG_{SWITCH}=y" not in (ROOT / "panel/sdkconfig.experimental").read_text())
    for name, flash in (("cores3bl", 16), ("ws206pwr", 32)):
        part, why = rail(board(rail=name, flash_mb=flash))
        check(f"{name} is on the line of a board that takes that image", part == {"driver": name, "addr": "0x34"}, why)
    for entry, image in ((board(flash_mb=4), "esp32s3-4mb"), (board(flash_mb=16, psram_type="quad"), "esp32s3-4mb-quad"),
                         (board("ESP32-C3", flash_mb=4), "esp32c3-4mb"), (board("ESP32", flash_mb=16), "esp32-4mb"),
                         (board("ESP32-P4", flash_mb=16), "esp32p4")):
        part, why = rail(entry)
        check(f"a board that takes the {image} image is refused", part is None and f"the {image} image" in str(why), (part, why))
    published = {name for name, target in json.loads((ROOT / "plugin/targets.json").read_text())["targets"].items() if target.get("publish")}
    check("the image that carries it is published", carrying <= published, published)
    print(f"test_rail_images: {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
