#!/usr/bin/env python3
# @req HW-64
"""board_io's controller table, run on the host over every board file and the reference corpus.

    python3 components/board_io/test/test_board_io.py

Compiles board_io_select.c with a small driver and asks it what each board's
controller and touch controller name. Owned boards are held to the family
their driver is (a rename that moves one fails here); every corpus entry is
classified so the counts are printed, and the chip id table is checked
against the buffer the probe reads it into. HW-65: with the drivers
panel_display.c's PANEL_DRIVERS table carries, no SPI/i80 corpus entry is
refused, ST7789 and ST7796 get their own driver, and a name nobody uses is
refused. Exits 1 on a failure.
"""
import re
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
    "": "unknown", "ST7735": "unknown", "JD9365": "jd9365", "ST7123": "st7123",
    "AXS15231B": "axs15231b", "SH8601Z": "sh8601", "CO5300": "co5300",
}
# Touch spellings the corpus uses (HW-66); GSL3680 stays unknown, its only driver being GPL-only.
TOUCH_SPELLINGS = {"CST328": "CST328", "AXS15231": "AXS15231B", "AXS15231B": "AXS15231B", "CHSC6540": "CHSC6x",
                   "CHSC6X": "CHSC6x", "GSL3680": "unknown", "FT6336U": "FT5x06", "CST816T": "CST816"}

# What the panel image does with names a board might give (HW-65).
CHOICES = {"XYZ9999": ("refused", "unknown"), "ST7789V": ("own", "st7789"), "ST7796S": ("own", "st7796"),
           "ILI9342C": ("own", "ili9341"), "": ("fallthrough", "ili9341"),
           "['ST7789', 'ILI9341']": ("fallthrough", "ili9341"), "ST7735S": ("fallthrough", "ili9341")}

DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_io.h"
int main(int count, char **words)
{
    char line[256];
    if (count > 2 && !strcmp(words[1], "expander")) {
        board_io_expander_kind_t kind = board_io_expander_kind(words[2]);
        printf("%s\n", kind == BOARD_IO_EXPANDER_CH422G ? "ch422g" : kind == BOARD_IO_EXPANDER_TCA9554 ? "tca9554"
                      : kind == BOARD_IO_EXPANDER_XL9535 ? "xl9535" : kind == BOARD_IO_EXPANDER_NONE ? "none" : "refused");
        return 0;
    }
    if (count > 3 && !strcmp(words[1], "override")) {
        const board_io_init_override_t *found = board_io_init_override(words[2], board_io_panel_kind(words[3]));
        for (int step = 0; found && step < found->count; step++) {
            const board_io_lcd_command_t *command = &found->commands[step];
            printf("%02x %u %u", command->command, (unsigned) command->length, command->delay_ms);
            for (size_t byte = 0; byte < command->length; byte++) {
                printf(" %02x", ((const unsigned char *) command->data)[byte]);
            }
            printf("\n");
        }
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "dsi")) {
        for (int kind = 0; kind < BOARD_IO_PANEL_KIND_COUNT; kind++) {
            printf("%s %d\n", board_io_panel_name((board_io_panel_kind_t) kind),
                   board_io_dsi_controller((board_io_panel_kind_t) kind));
        }
        return 0;
    }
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
    board_io_panel_kind_t carried[16];
    int carried_count = 0;
    for (int word = 2; count > 1 && !strcmp(words[1], "choose") && word < count && carried_count < 16; word++) {
        for (int kind = 0; kind < BOARD_IO_PANEL_KIND_COUNT; kind++) {
            if (!strcmp(words[word], board_io_panel_name((board_io_panel_kind_t) kind))) {
                carried[carried_count++] = (board_io_panel_kind_t) kind;
            }
        }
    }
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        if (count > 1 && !strcmp(words[1], "choose")) {
            board_io_panel_kind_t kind;
            static const char *const CHOICES[] = {"own", "fallthrough", "refused"};
            board_io_lcd_choice_t choice = board_io_lcd_choice(line, carried, carried_count, &kind);
            printf("%s\t%s\n", CHOICES[choice], board_io_panel_name(kind));
            continue;
        }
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
                    str(source), str(COMPONENT / "board_io_select.c"), str(COMPONENT / "board_io_init.c")], check=True)
    return program


def classify(program, names, *mode):
    """{name: (panel family, touch family)}, or with `mode` ("choose", carried...) {name: (choice, family)}."""
    answer = subprocess.run([str(program), *mode], input="".join(f"{name}\n" for name in names),
                            capture_output=True, text=True, check=True).stdout.splitlines()
    return {name: tuple(line.split("\t")) for name, line in zip(names, answer)}


def panel_carried():
    """The families panel_display.c's PANEL_DRIVERS table names, read from the source."""
    text = (ROOT / "panel" / "main" / "panel_display.c").read_text()
    table = text.split("PANEL_DRIVERS[] = {", 1)[1].split("};", 1)[0]
    return [kind.lower() for kind in re.findall(r"\{BOARD_IO_PANEL_(\w+),", table)]


def choose(program, carried, names):
    return classify(program, names, "choose", *carried)


def check_expander(program):
    """HW-67: chip names, and one io_expander block read the same by boardnvs (NVS) and mksite (setup line)."""
    for chip, want in {"CH422G": "ch422g", "TCA9554": "tca9554", "PCA9554A": "tca9554", "XL9535": "xl9535",
                       "": "none", "PCA9557": "refused", "AW9523": "refused"}.items():
        got = subprocess.run([str(program), "expander", chip or " "], capture_output=True, text=True,
                             check=True).stdout.strip()
        check(got == want, f"expander {chip!r} is {got}, expected {want}")
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    import mksite
    import boardnvs
    # The Waveshare ESP32-S3-Touch-LCD-4.3's wiring (Espressif's board header): TP_RST IO1, LCD_RST IO3, BL IO2, INT 4.
    board = {"id": "expander-fixture", "mcu": {"chip": "ESP32-S3"},
             "touch": {"controller": "GT911", "addr": "0x5D", "pins": {"sda": 8, "scl": 9, "int": 4, "rst": "none"}},
             "io_expander": {"chip": "CH422G", "bus": "touch", "addr": "0x24", "backlight": 2, "lcd_reset": 3,
                             "touch_reset": 1}}
    check(boardgen.expander_of(board) == ("CH422G", 0x24, 8, 9, [2, 3, -1, 1], 0b1010),
          f"both resets are active low by default; boardgen reads {boardgen.expander_of(board)}")
    flat_touch = {"sda": 8, "scl": 9, "int": 4, "rst": "none", "controller": "GT911", "addr": "0x5D"}   # mksite flattens
    line = mksite.expander_setup(board, flat_touch)
    check(line == ["exp=CH422G", "expa=36", "expbus=8,9", "expio=2,3,-1,1", "explow=10", "tirq=4", "tadr=93"],
          f"mksite writes {line}")
    check(boardnvs.gt911_rows(board["touch"], board["touch"]["pins"], board) == [("tirq", "i32", 4), ("tadr", "i32", 0x5D)],
          "boardnvs carries a GT911's INT beside an expander touch reset")
    high = dict(board, io_expander=dict(board["io_expander"], active_high=["touch_reset"], active_low=["backlight"]))
    check(boardgen.expander_of(high)[5] == 0b0011, f"active_high and active_low turn a role: {boardgen.expander_of(high)}")
    check(mksite.expander_setup(high, flat_touch)[4] == "explow=3", "mksite applies the same rule")
    for bad in ({"active_low": ["lcd_reset"], "active_high": ["lcd_reset"]}, {"active_low": ["reset"]}):
        try:
            boardgen.expander_of(dict(board, io_expander=dict(board["io_expander"], **bad)))
            check(False, f"io_expander {bad} is ambiguous and must be refused")
        except SystemExit:
            pass


def check_power():
    """HW-83: a board file's power_enable read the same by boardgen, boardnvs (NVS) and mksite (setup line)."""
    sys.path.insert(0, str(ROOT / "tools"))
    import boardgen
    import boardnvs
    import mksite
    board = mksite.read_board_text("id: power-fixture\npower_enable:\n  - {gpio: 15, level: high}\n  - {gpio: 16, level: low}\n")
    check(boardgen.power_enable_text(board) == "15:1,16:0", f"the small reader and boardgen read {board}")
    fixture = (ROOT / "boards" / "dlc35010r.yml").read_text() + "\npower_enable:\n  - {gpio: 17, level: high}\n"
    line = mksite.board_setup(mksite.read_board_text(fixture), unverified_ok=True) or ""
    check(line.endswith(" pwr=17:1"), f"mksite ends the line with pwr=: {line}")
    rows = boardnvs.rows(dict(boardgen.yaml.safe_load(fixture)))
    check(("pwr", "string", "17:1") in rows, "boardnvs writes the NVS row pwr")
    check(not [row for row in boardnvs.rows(boardgen.yaml.safe_load((ROOT / "boards" / "dlc35010r.yml").read_text()))
               if row[0] == "pwr"], "a board without power_enable writes no pwr")
    for bad in ([{"gpio": 15}], [{"gpio": 49, "level": "high"}], [{"gpio": 15, "level": "high"}] * 2,
                [{"gpio": gpio, "level": "low"} for gpio in range(5)], [{"pin": 15, "level": "high"}]):
        try:
            boardgen.power_enable_text({"id": "bad", "power_enable": bad})
            check(False, f"power_enable {bad} must be refused")
        except SystemExit:
            pass


def check_dsi(program):
    """HW-69: which families speak DSI, and the init overrides held to what their boards measured."""
    capable = dict(line.split() for line in
                   subprocess.run([str(program), "dsi"], capture_output=True, text=True, check=True).stdout.splitlines())
    want = {"ek79007", "jd9365", "jd9165", "ili9881c", "st7703", "st7123", "st7121", "st7701"}
    check({name for name, on in capable.items() if on == "1"} == want, f"DSI families {capable}")
    steps = subprocess.run([str(program), "override", "waveshare-p4-7b", "EK79007"], capture_output=True, text=True,
                           check=True).stdout.splitlines()
    check(steps == [f"{register:02x} 1 0 88" for register in range(0x80, 0x87)] + ["11 0 120"],
          f"waveshare-p4-7b's EK79007 override is the measured flat gamma then sleep-out: {steps}")
    d1001 = subprocess.run([str(program), "override", "seeed-reterminal-d1001", "JD9365"], capture_output=True,
                           text=True, check=True).stdout.splitlines()
    check(d1001 == ["11 1 500 00", "e0 1 0 00", "e1 1 0 93", "e2 1 0 65", "e3 1 0 f8", "80 1 0 01", "e0 1 0 00",
                    "29 1 50 00"], f"the reTerminal D1001's JD9365 override is Seeed's short sequence: {d1001}")
    none = subprocess.run([str(program), "override", "waveshare-p4-7b", "JD9365"], capture_output=True, text=True,
                          check=True).stdout
    check(none == "", "an override applies to its own controller only")
    for path in sorted((ROOT / "boards").glob("*.yml")):
        board = yaml.safe_load(path.read_text()) or {}
        panel = board.get("panel") or {}
        if board.get("id") and panel.get("interface") == "mipi_dsi":
            family = classify(program, [str(panel.get("controller"))])[str(panel.get("controller"))][0]
            check(capable.get(family) == "1", f"{board['id']}: {family} is not a DSI family")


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
    names += list(SPELLINGS) + list(TOUCH_SPELLINGS)
    families = classify(program, names)
    for board in boards:
        panel = str((board.get("panel") or {}).get("controller", ""))
        check(families[panel][0] == OWNED_PANEL.get(board["id"]),
              f"{board['id']}: {panel!r} is {families[panel][0]}, expected {OWNED_PANEL.get(board['id'])}")
        touch = (board.get("touch") or {}).get("controller")
        if touch:
            check(families[str(touch)][1] == OWNED_TOUCH.get(board["id"]),
                  f"{board['id']}: touch {touch!r} is {families[str(touch)][1]}")
    for spelling, family in TOUCH_SPELLINGS.items():
        check(families[spelling][1] == family, f"touch {spelling!r} is {families[spelling][1]}, expected {family}")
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


EPAPER = re.compile(r"^(?:IL38|IT89|GDE|UC81|JD79|SSD16[78]|EPD)", re.I)


def is_epaper(entry):
    """An e-paper panel (a busy line, or an e-paper controller's name) never takes an LCD driver."""
    return "busy" in (entry.get("pins") or {}) or bool(EPAPER.match(str((entry.get("panel") or {}).get("controller") or "")))


def check_choice(program, boards, families, corpus):
    """HW-65: no SPI/i80 corpus entry refused, owned boards on their own driver, a name nobody uses refused."""
    carried = panel_carried()
    check({"ili9341", "st7789", "st7796", "axs15231b", "sh8601", "co5300"} <= set(carried),
          f"the panel carries {carried}")
    lcd = [entry for entry in corpus if (entry.get("panel") or {}).get("bus") in ("spi", "i80") and not is_epaper(entry)]
    lcd_names = [str(entry["panel"].get("controller") or "") for entry in lcd]
    choices = choose(program, carried, lcd_names + list(CHOICES))
    for entry, name in zip(lcd, lcd_names):
        check(choices[name][0] != "refused", f"corpus {entry['id']}: {name!r} would be refused")
    for name, want in CHOICES.items():
        check(choices[name] == want, f"{name!r} chose {choices[name]}, expected {want}")
    fallthrough = sum(1 for name in lcd_names if choices[name][0] == "fallthrough")
    print(f"spi/i80 corpus entries: {len(lcd)}, {fallthrough} still on the ILI9341 fallthrough")
    for board in boards:
        panel = board.get("panel") or {}
        if panel.get("interface") in ("spi", "i80") and families[str(panel.get("controller"))][0] not in (
                "ssd1683", "uc8179"):
            got = choose(program, carried, [str(panel["controller"])])[str(panel["controller"])]
            check(got == ("own", OWNED_PANEL[board["id"]]), f"{board['id']} chose {got}")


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
UNKNOWN, FT5X06, GT911, CST816, XPT2046, CST328 = 0, 1, 2, 3, 4, 5


def check_tries(program):
    """The touch chain resets once and tries a GT911 on both addresses, the board's first. @req HW-64"""
    for named, address in ((GT911, 0), (GT911, 0x5D), (GT911, 0x14), (FT5X06, 0), (CST816, 0), (UNKNOWN, 0), (XPT2046, 0), (CST328, 0)):
        rows = [tuple(map(int, run(program, "tries", named, address)[i:i + 3])) for i in range(0, 12, 3)]
        what = f"tries for kind {named} at 0x{address:02x}: {rows}"
        check([r[2] for r in rows] == [1, 0, 0, 0], f"{what}: only the first attempt resets")
        gt911 = sorted(r[1] for r in rows if r[0] == GT911)
        check(gt911 == ([0x14] if named == CST328 else [0x14, 0x5D]), f"{what}: a GT911 on 0x14 always, on 0x5D too unless a CST328 is named")
        check({r[0] for r in rows} >= {FT5X06, GT911, CST816}, f"{what}: FT5x06, GT911 and CST816 each tried")
        first = rows[0]
        check(first[0] == (FT5X06 if named in (UNKNOWN, XPT2046) else named), f"{what}: the named family first")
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
        families = check_owned(program, boards)
        corpus = check_corpus(program)
        check_choice(program, boards, families, corpus)
        check_expander(program)
        check_power()
        check_dsi(program)
        check_ids(program)
        check_tries(program)
        check_range(program)

    for failure in failures:
        print("FAIL:", failure)
    print(f"board_io: {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
