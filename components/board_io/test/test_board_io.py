#!/usr/bin/env python3
# @req HW-64
"""board_io's controller table, run on the host over every board file and the reference corpus.

    python3 components/board_io/test/test_board_io.py

Compiles board_io_select.c with a small driver and asks it what each board's
controller and touch controller name. Owned boards are held to the family
their driver is (a rename that moves one fails here); every corpus entry is
classified so the counts are printed, and the chip id table is checked
against the buffer the probe reads it into. Exits 1 on a failure.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent
ROOT = COMPONENT.parent.parent

# What each owned board's file names, and the family its driver is.
OWNED_PANEL = {
    "dis03024h": "ili9341", "dis08070h": "unknown", "dlc35010r": "ili9488",
    "esp32-2424s012": "gc9a01", "esp32-4848s040c": "st7701", "m5dial": "gc9a01",
    "nm-epd-420": "ssd1683", "trmnl-og-75": "uc8179", "waveshare-p4-7b": "ek79007",
}
OWNED_TOUCH = {
    "dis03024h": "XPT2046", "dis08070h": "GT911", "dlc35010r": "FT5x06", "esp32-2424s012": "CST816",
    "esp32-4848s040c": "GT911", "m5dial": "FT5x06", "waveshare-p4-7b": "GT911",
}
# The spellings the corpus and vendors use, against the family.
SPELLINGS = {
    "ST7789V": "st7789", "st7789v3": "st7789", "ILI9341V": "ili9341", "ILI9342C": "ili9341",
    "GC9A01A": "gc9a01", "gc9a01": "gc9a01", "ST7796S": "st7796", "ST7701S": "st7701",
    "ST7789 / ILI9341 runtime auto-detected": "st7789", "SSD1683:bwy": "ssd1683",
    "": "unknown", "ST7735": "unknown", "JD9365": "unknown",
}

DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_io.h"
int main(int count, char **words)
{
    char line[256];
    if (count > 1 && !strcmp(words[1], "ids")) {
        for (int address = 0; address < 128; address++) {
            const board_io_chip_id_t *id = board_io_chip_id_for((uint8_t) address);
            if (id) printf("%d %d %d\n", address, id->length, id->register_length);
        }
        printf("known %d\n", BOARD_IO_KNOWN_I2C_COUNT);
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "tries")) {   /* tries <kind> <address>: kind address reset, per attempt */
        board_io_touch_try_t tries[BOARD_IO_TOUCH_TRIES];
        board_io_touch_tries((board_io_touch_kind_t) atoi(words[2]), (uint16_t) strtol(words[3], NULL, 0), tries);
        for (int i = 0; i < BOARD_IO_TOUCH_TRIES; i++) printf("%d %d %d\n", tries[i].kind, tries[i].address, tries[i].reset);
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "range")) {   /* range b0 b1 b2 b3 x_max y_max: verdict gx gy */
        uint8_t reg[4];
        for (int i = 0; i < 4; i++) reg[i] = (uint8_t) strtol(words[2 + i], NULL, 0);
        int gx, gy, verdict = board_io_gt911_range(reg, atoi(words[6]), atoi(words[7]), &gx, &gy);
        printf("%d %d %d\n", verdict, gx, gy);
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "scale")) {   /* scale v from to */
        printf("%d\n", board_io_touch_scale((uint16_t) atoi(words[2]), atoi(words[3]), atoi(words[4])));
        return 0;
    }
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        printf("%s\t%s\n", board_io_panel_name(board_io_panel_kind(line)),
               board_io_touch_name(board_io_touch_kind(line)));
    }
    return 0;
}
"""

failures = []


def check(ok, what):
    if not ok:
        failures.append(what)


def build(directory):
    source = Path(directory) / "driver.c"
    source.write_text(DRIVER)
    program = Path(directory) / "board_io_driver"
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", f"-I{COMPONENT / 'include'}", "-o", str(program),
                    str(source), str(COMPONENT / "board_io_select.c")], check=True)
    return program


def classify(program, names):
    """{name: (panel family, touch family)}."""
    answer = subprocess.run([str(program)], input="".join(f"{name}\n" for name in names),
                            capture_output=True, text=True, check=True).stdout.splitlines()
    return {name: tuple(line.split("\t")) for name, line in zip(names, answer)}


def owned_boards():
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text()) or {}
        if board.get("id"):
            yield board


def check_owned(program, boards):
    """Every owned board's panel and touch controller, and the spellings tables; the families, by name."""
    check({b["id"] for b in boards} == set(OWNED_PANEL), "every owned board has an expected panel family")
    names = [str((b.get("panel") or {}).get("controller", "")) for b in boards]
    names += [str((b.get("touch") or {}).get("controller", "")) for b in boards]
    names += list(SPELLINGS)
    families = classify(program, names)
    for board in boards:
        panel = str((board.get("panel") or {}).get("controller", ""))
        check(families[panel][0] == OWNED_PANEL.get(board["id"]),
              f"{board['id']}: {panel!r} is {families[panel][0]}, expected {OWNED_PANEL.get(board['id'])}")
        touch = (board.get("touch") or {}).get("controller")
        if touch:
            check(families[str(touch)][1] == OWNED_TOUCH.get(board["id"]),
                  f"{board['id']}: touch {touch!r} is {families[str(touch)][1]}")
    for spelling, family in SPELLINGS.items():
        check(families[spelling][0] == family, f"{spelling!r} is {families[spelling][0]}, expected {family}")
    return families


def check_corpus(program):
    """Every corpus entry classified, the counts printed; the corpus, for the checks after."""
    corpus = yaml.safe_load((ROOT / "boards" / "reference" / "esp32-display-pinmaps.yaml").read_text())["boards"]
    controllers = [str((entry.get("panel") or {}).get("controller") or "") for entry in corpus]
    corpus_families = classify(program, controllers)
    counts = {}
    for name in controllers:
        counts[corpus_families[name][0]] = counts.get(corpus_families[name][0], 0) + 1
    print("corpus panel families:", ", ".join(f"{k} {v}" for k, v in sorted(counts.items(), key=lambda kv: -kv[1])))
    return corpus


def check_ids(program):
    """The chip id table against the buffer the probe reads it into."""
    ids = subprocess.run([str(program), "ids"], capture_output=True, text=True, check=True).stdout.splitlines()
    for line in ids[:-1]:
        address, length, register_length = map(int, line.split())
        check(length <= 4, f"chip id at 0x{address:02x} reads {length} bytes; the probe's buffer holds 4")
        check(1 <= register_length <= 2, f"chip id at 0x{address:02x} sends {register_length} register bytes")
    check(ids[-1].startswith("known ") and int(ids[-1].split()[1]) > 0, "the known-address table is not empty")



def run(program, *words):
    return subprocess.run([str(program), *map(str, words)], capture_output=True, text=True, check=True).stdout.split()


# board_io.h's enum values, as the driver prints them.
UNKNOWN, FT5X06, GT911, CST816 = 0, 1, 2, 3


def check_tries(program):
    """The touch chain resets once and tries a GT911 on both addresses, the board's first. @req HW-64"""
    for named, address in ((GT911, 0), (GT911, 0x5D), (GT911, 0x14), (FT5X06, 0), (CST816, 0), (UNKNOWN, 0)):
        rows = [tuple(map(int, run(program, "tries", named, address)[i:i + 3])) for i in range(0, 12, 3)]
        what = f"tries for kind {named} at 0x{address:02x}: {rows}"
        check([r[2] for r in rows] == [1, 0, 0, 0], f"{what}: only the first attempt resets")
        check(sorted(r[1] for r in rows if r[0] == GT911) == [0x14, 0x5D], f"{what}: a GT911 on 0x5D and 0x14")
        check({r[0] for r in rows} == {FT5X06, GT911, CST816}, f"{what}: every I2C family once at least")
        first = rows[0]
        check(first[0] == (named if named in (GT911, CST816) else FT5X06), f"{what}: the named family first")
        if named == GT911:
            check(first[1] == (0x14 if address == 0x14 else 0x5D), f"{what}: the board's GT911 address first")


def check_range(program):
    """A GT911's stored output range: kept, scaled from, or refused as no range. @req HW-64"""
    same, scale, unusable = 0, 1, 2
    check(run(program, "range", 0x20, 0x03, 0xE0, 0x01, 800, 480) == [str(same), "800", "480"], "800x480 matches")
    check(run(program, "range", 0x00, 0x04, 0x58, 0x02, 480, 480)[:1] == [str(scale)], "1024x600 on 480x480 scales")
    check(run(program, "range", 0, 0, 0xE0, 0x01, 800, 480)[:1] == [str(unusable)], "a zero range is unusable")
    check(run(program, "range", 0x01, 0x10, 0xE0, 0x01, 800, 480)[:1] == [str(unusable)], "4097 is unusable")
    for v, frm, to, want in ((0, 1024, 480, 0), (512, 1024, 480, 240), (1024, 1024, 480, 480), (2000, 1024, 480, 480)):
        check(run(program, "scale", v, frm, to) == [str(want)], f"scale {v} of {frm} onto {to} is {want}")


def main():
    with tempfile.TemporaryDirectory() as directory:
        program = build(directory)
        boards = list(owned_boards())
        check_owned(program, boards)
        check_corpus(program)
        check_ids(program)
        check_tries(program)
        check_range(program)

    for failure in failures:
        print("FAIL:", failure)
    print(f"board_io: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
