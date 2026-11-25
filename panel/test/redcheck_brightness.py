#!/usr/bin/env python3
"""Show test_panel_brightness and test_board_io_backlight failing when a rule of the backlight level is broken.

    python3 panel/test/redcheck_brightness.py

Each mutant breaks one rule in a copy of one source under a temporary directory, builds the test of that source against it
and expects it red. NOT RED or BROKEN MUTATION, or a test not green on the unbroken tree, exits non-zero. The tree is never
written. @req UI-120 @req HW-180 @req HW-198
"""

import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TEST = Path(__file__).resolve().parent
MAIN = TEST.parent / "main"
BOARD_IO = TEST.parent.parent / "components" / "board_io"
LEVEL, DUTY = MAIN / "panel_brightness.c", BOARD_IO / "board_io_backlight.c"
TESTS = {LEVEL: (TEST / "test_panel_brightness.c", [MAIN]), DUTY: (BOARD_IO / "test" / "test_board_io_backlight.c", [BOARD_IO / "include"])}

# (file, rule, old text, new text): old occurs once in its file.
MUTANTS = [
    (LEVEL, "a level past 100 is taken", "return level >= PANEL_BRIGHTNESS_MIN && level <= PANEL_BRIGHTNESS_MAX;", "return level >= PANEL_BRIGHTNESS_MIN;"),
    (LEVEL, "level 0 is taken", "return level >= PANEL_BRIGHTNESS_MIN && level <= PANEL_BRIGHTNESS_MAX;", "return level <= PANEL_BRIGHTNESS_MAX;"),
    (LEVEL, "a stored level out of range is kept", ".level = level_ok(kept) ? kept : PANEL_BRIGHTNESS_MAX", ".level = kept ? kept : PANEL_BRIGHTNESS_MAX"),
    (LEVEL, "the default level is written", "brightness->stored = brightness->level;\n    io->show", "brightness->stored = 0;\n    io->show"),
    (LEVEL, "the same level counts as a move", "if (level != brightness->level) {", "if (1) {"),
    (LEVEL, "a level set while dim is shown without its share", "        brightness->noticed = false;\n        brightness->io->show(brightness->io->context, shown_level(brightness));", "        brightness->noticed = false;\n        brightness->io->show(brightness->io->context, level);"),
    (LEVEL, "a move is never said", "        brightness->noticed = false;\n", ""),
    (LEVEL, "a level nobody moved is said", "    if (!brightness->noticed) {", "    if (1) {"),
    (LEVEL, "a drag is said at every poll", "int64_t due = brightness->noticed_ms + PANEL_BRIGHTNESS_NOTICE_INTERVAL_MS;", "int64_t due = 0;"),
    (LEVEL, "the first notice waits", ".noticed_ms = -PANEL_BRIGHTNESS_NOTICE_INTERVAL_MS", ".noticed_ms = 0"),
    (LEVEL, "dim shows the whole level", "return brightness->dim ? (share < PANEL_BRIGHTNESS_MIN ? PANEL_BRIGHTNESS_MIN : share) : brightness->level;", "return brightness->level;"),
    (LEVEL, "a dim share can reach 0", "(share < PANEL_BRIGHTNESS_MIN ? PANEL_BRIGHTNESS_MIN : share)", "share"),
    (LEVEL, "dim shows again when it did not change", "if (dim != brightness->dim) {", "if (1) {"),
    (LEVEL, "no minute between writes", "    if (brightness->level != brightness->stored) {\n        int64_t due = brightness->written_ms + PANEL_BRIGHTNESS_WRITE_INTERVAL_MS;", "    if (brightness->level != brightness->stored) {\n        int64_t due = 0;"),
    (LEVEL, "the first write waits a minute", ".written_ms = -PANEL_BRIGHTNESS_WRITE_INTERVAL_MS", ".written_ms = 0"),
    (LEVEL, "a write waits when none is pending", "    if (brightness->level != brightness->stored) {\n        int64_t due", "    if (1) {\n        int64_t due"),
    (LEVEL, "a flush writes nothing", "    brightness->written_ms = now_ms;\n    if (brightness->io->store(brightness->io->context, brightness->level)) {\n        brightness->stored = brightness->level;\n    }\n", ""),
    (LEVEL, "a flush of an unchanged level writes", "{\n    if (brightness->level == brightness->stored) {\n        return;\n    }\n", "{\n"),
    (LEVEL, "a refused write counts as stored", "    if (brightness->io->store(brightness->io->context, brightness->level)) {\n        brightness->stored = brightness->level;\n    }\n", "    brightness->io->store(brightness->io->context, brightness->level);\n    brightness->stored = brightness->level;\n"),
    (LEVEL, "a refused write is tried again at once", "    brightness->written_ms = now_ms;\n", ""),
    (LEVEL, "a refused write is forgotten", "wait = brightness->level == brightness->stored ? wait : wait_least(wait, PANEL_BRIGHTNESS_WRITE_INTERVAL_MS);", "wait = wait;"),
    (DUTY, "an active-low pin is not inverted", "return active_low ? full - lit : lit;", "return lit;"),
    (DUTY, "a level past 100 is more than full", "(level > BOARD_IO_BACKLIGHT_LEVEL_MAX ? BOARD_IO_BACKLIGHT_LEVEL_MAX : level)", "level"),
    (DUTY, "level 1 has no floor", "BOARD_IO_BACKLIGHT_FLOOR_PERCENT * steps +", "0 * steps +"),
    (DUTY, "off is not off", "if (level >= BOARD_IO_BACKLIGHT_LEVEL_MIN) {", "if (1) {"),
    (DUTY, "0 Hz is a rate", "rate >= BOARD_IO_BACKLIGHT_RATE_MIN &&", "rate >= 0 &&"),
    (DUTY, "a rate has no ceiling", " && rate <= BOARD_IO_BACKLIGHT_RATE_MAX", ""),
    (DUTY, "an emissive controller waits for a pin", "    if (board_io_backlight_emissive(wiring->kind)) {\n        return BOARD_IO_BACKLIGHT_COMMAND;", "    if (board_io_backlight_emissive(wiring->kind) && wiring->pin >= 0) {\n        return BOARD_IO_BACKLIGHT_COMMAND;"),
    (DUTY, "an expander's line dims", "    if (wiring->expander) {\n        return BOARD_IO_BACKLIGHT_SWITCH;", "    if (wiring->expander && wiring->pwm_hz == 0) {\n        return BOARD_IO_BACKLIGHT_SWITCH;"),
    (DUTY, "a GPIO without a rate dims", "return board_io_backlight_rate_ok(wiring->pwm_hz) ?", "return wiring->pwm_hz >= 0 ?"),
    (DUTY, "a missing pin switches", "    if (wiring->pin < 0) {\n        return BOARD_IO_BACKLIGHT_NONE;", "    if (wiring->pin < 0) {\n        return BOARD_IO_BACKLIGHT_SWITCH;"),
    (DUTY, "e-paper has a backlight", "wiring->kind == BOARD_IO_PANEL_SSD1683 || wiring->kind == BOARD_IO_PANEL_UC8179", "0"),
    (DUTY, "the AMOLED brightness is not clamped", "return (uint8_t) (value > 255 ? 255 : value);", "return (uint8_t) value;"),
    (DUTY, "the AMOLED brightness keeps the 10-bit duty", "BOARD_IO_BACKLIGHT_BITS - 8", "0"),
]


def verdict(file, text, scratch, label):
    """True when the test of `file` fails on `text`, False when it passes, None when it does not build."""
    directory = Path(scratch, label)
    directory.mkdir()
    source = directory / file.name
    source.write_text(text, encoding="utf-8")
    test, includes = TESTS[file]
    binary = directory / "test"
    build = subprocess.run(["cc", "-Wall", "-Wextra", "-o", str(binary), str(test), str(source), *[f"-I{path}" for path in includes],
                            f"-I{BOARD_IO / 'include'}"], cwd=TEST, capture_output=True, text=True, check=False)
    if build.returncode:
        return None
    return subprocess.run([str(binary)], cwd=directory, capture_output=True, text=True, check=False).returncode != 0


def main():
    if len(sys.argv) != 1:
        print(__doc__)
        sys.exit(0 if sys.argv[1] in ("-h", "--help") else 2)
    originals = {file: file.read_text(encoding="utf-8") for file in TESTS}
    with tempfile.TemporaryDirectory() as scratch:
        for file in TESTS:
            if verdict(file, originals[file], scratch, f"original{file.stem}") is not False:
                sys.exit(f"the test of {file.name} is not green on the unbroken source")

        def judge(numbered):
            number, (file, rule, old, new) = numbered
            once = originals[file].count(old) == 1
            found = verdict(file, originals[file].replace(old, new), scratch, f"mutant{number}") if once else None
            return ("red      " if found else "NOT RED  " if found is False else "BROKEN MUTATION  ") + rule, found is True

        with ThreadPoolExecutor(max_workers=4) as pool:
            results = list(pool.map(judge, enumerate(MUTANTS)))
    for line, _ in results:
        print(line)
    bad = sum(not red for _, red in results)
    print(f"{len(MUTANTS) - bad} of {len(MUTANTS)} mutants red")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
