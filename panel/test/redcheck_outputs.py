#!/usr/bin/env python3
"""Show test_panel_outputs and test_board_io_out failing when a rule of the outputs is broken, and the source rule that
no crash or watchdog path touches an output.

    python3 panel/test/redcheck_outputs.py

Each mutant breaks one rule in a copy of one source under a temporary directory, builds both tests against it and expects
one red. NOT RED or BROKEN MUTATION, a test not green on the unbroken tree, or a grep that passes after a planted call,
exits non-zero. The tree is never written. @req DEV-42 @req HW-172
"""

import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TEST = Path(__file__).resolve().parent
MAIN = TEST.parent / "main"
BOARD_IO = TEST.parent.parent / "components" / "board_io"
SHIM = TEST.parent.parent / "plugin" / "host" / "shim"
PANEL_SOURCE, PARSER_SOURCE, TOKENS_SOURCE = MAIN / "panel_outputs.c", BOARD_IO / "board_io_out.c", BOARD_IO / "board_io_tokens.h"

# (file, rule, old text, new text): old occurs once in its file.
MUTANTS = [
    (PANEL_SOURCE, "restore ignores the reset reason", "} else if (restores(output) && cause == PANEL_OUTPUTS_CAUSE_FAULT) {", "} else if (0) {"),
    (PANEL_SOURCE, "a brownout counts as clean", "    default:\n        return PANEL_OUTPUTS_CAUSE_FAULT;", "    case ESP_RST_BROWNOUT:\n        return PANEL_OUTPUTS_CAUSE_POWER_ON;\n    default:\n        return PANEL_OUTPUTS_CAUSE_FAULT;"),
    (PANEL_SOURCE, "a restart nobody planned counts as planned", "return restart_planned ? PANEL_OUTPUTS_CAUSE_PLANNED : PANEL_OUTPUTS_CAUSE_FAULT;", "return PANEL_OUTPUTS_CAUSE_PLANNED;"),
    (PANEL_SOURCE, "an off output writes NVS", "if (restores(&outputs->output[index]) && !state_equal(&outputs->output[index].target", "if (!state_equal(&outputs->output[index].target"),
    (PANEL_SOURCE, "no debounce on the NVS write", "int64_t due = outputs->written_ms + PANEL_OUTPUTS_WRITE_INTERVAL_MS;\n        if (now_ms >= due) {\n            image_write", "int64_t due = outputs->written_ms;\n        if (now_ms >= due) {\n            image_write"),
    (PANEL_SOURCE, "the level is set after the pin turns to an output", "io->pin_level(io->context, output->entry.pins[0], relay_level(&output->entry, &output->state));\n        if (first) {\n            io->pin_output(io->context, output->entry.pins[0]);\n        }", "if (first) {\n            io->pin_output(io->context, output->entry.pins[0]);\n        }\n        io->pin_level(io->context, output->entry.pins[0], relay_level(&output->entry, &output->state));"),
    (PANEL_SOURCE, "an LED pin is set after its channel takes it", "io->pin_level(io->context, pin, duty * 2 >= PANEL_OUTPUTS_PWM_FULL);\n        if (!io->pwm_attach(", "if (!io->pwm_attach("),
    (PANEL_SOURCE, "an active-low duty is not inverted", "return entry->level ? active : PANEL_OUTPUTS_PWM_FULL - active;", "return active;"),
    (PANEL_SOURCE, "a relay's level ignores its active level", "return state->on == (entry->level == 1) ? 1 : 0;", "return state->on ? 1 : 0;"),
    (PANEL_SOURCE, "full brightness does not hold the pin", "unsigned active = value == COLOUR_MAX ? PANEL_OUTPUTS_PWM_FULL : value;", "unsigned active = value;"),
    (PANEL_SOURCE, "a retained command is applied", "    if (retained) {\n        outputs->counters.retained++;\n        return PANEL_OUTPUTS_RETAINED;\n    }", ""),
    (PANEL_SOURCE, "an undeclared name is accepted", "    if (!output) {\n        outputs->counters.unknown_name++;", "    if (!output && 0) {\n        outputs->counters.unknown_name++;"),
    (PANEL_SOURCE, "a relay has no interval", "&& now_ms - output->changed_ms < PANEL_OUTPUTS_RELAY_INTERVAL_MS) {", "&& 0) {"),
    (PANEL_SOURCE, "the battery floor is ignored", "} else if (battery_low) {", "} else if (0) {"),
    (PANEL_SOURCE, "boot on reads the battery for nothing", "wants_battery |= entries[index].boot != BOARD_IO_OUT_BOOT_OFF && !entries[index].boot_unknown;", "wants_battery = true;"),
    (PANEL_SOURCE, "an image for another line is restored", "image->signature == outputs->signature;", "1;"),
    (PANEL_SOURCE, "a forced-off start leaves the image saying on", "bool have_image = wants_image && image_read(outputs, &image);", "bool have_image = wants_image && cause != PANEL_OUTPUTS_CAUSE_FAULT && image_read(outputs, &image);"),
    (PANEL_SOURCE, "a bad command is accepted", "return !*space_skip(text + 1) && command_named(command);", "return true;"),
    (PANEL_SOURCE, "a tone outlasts its length", "if (output->state.on && now_ms >= output->silent_ms) {", "if (0) {"),
    (PANEL_SOURCE, "a tone out of range is accepted", "|| number < minimum || number > maximum) {", ") {"),
    (PANEL_SOURCE, "a tone member reaches a relay", "} else if (kind == BOARD_IO_OUT_BUZZER && !strcmp(key, \"hz\")) {", "} else if (!strcmp(key, \"hz\")) {"),
    (PANEL_SOURCE, "a colour over 255 is accepted", "if (digits == 0 || number > COLOUR_MAX ||", "if (digits == 0 ||"),
    (PANEL_SOURCE, "a light member reaches a relay", "} else if (is_led && !strcmp(key, \"rgb\")) {", "} else if (!strcmp(key, \"rgb\")) {"),
    (PANEL_SOURCE, "the flush before a restart writes nothing", "    if (image_pending(outputs)) {\n        image_write(outputs, now_ms);\n    }\n}", "}"),
    (PARSER_SOURCE, "an unknown boot word refuses the line", "        entry->boot_unknown = strcmp(token, \"off\") != 0;", "        return strcmp(token, \"off\") == 0;"),
    (PARSER_SOURCE, "a pin may repeat", "        if (*used & bit) {\n            return false;\n        }", ""),
    (PARSER_SOURCE, "a fifth entry is read", "if (count == BOARD_IO_OUT_MAX || !(at", "if (!(at"),
    (PARSER_SOURCE, "an unknown kind is read as a relay", "    } else {\n        return false;\n    }\n    int level_at", "    } else {\n        entry->kind = BOARD_IO_OUT_RELAY;\n        entry->pin_count = 1;\n    }\n    int level_at"),
    (PARSER_SOURCE, "a second LED is read", "        if (leds > 1 || buzzers > 1) {", "        if (leds > 9 || buzzers > 1) {"),
    (PARSER_SOURCE, "a second buzzer is read", "        if (leds > 1 || buzzers > 1) {", "        if (leds > 1 || buzzers > 9) {"),
    (PARSER_SOURCE, "a buzzer takes a boot word", "        return tokens == level_at + 1;   /* no boot word", "        return tokens >= level_at + 1;   /* no boot word"),
    (PARSER_SOURCE, "a leading zero is read", "(length == 2 && (token[0] == '0' || !is_digit(token[1])))", "(length == 2 && !is_digit(token[1]))"),
    (PARSER_SOURCE, "GPIO 49 is read", "return pin <= 48 ? pin : -1;", "return pin;"),
    (TOKENS_SOURCE, "a trailing comma is read", " || (at[length] == ',' && !at[length + 1])", ""),
    (PARSER_SOURCE, "a level of 2 is read", "if (strcmp(token[level_at], \"0\") && strcmp(token[level_at], \"1\")) {", "if (0) {"),
    (TOKENS_SOURCE, "an empty token is skipped", "        *at = '\\0';\n    }\n}", "        *at = '\\0';\n        while (at[1] == ':') {\n            at++;\n        }\n    }\n}"),
]

# Files no crash, watchdog or restart-on-fault path may name: an output moves only on a command, a boot policy or a planned restart.
FAULT_PATHS = ["panel_wdog.c", "crash_report.c", "doc_guard.c", "control_lapse.c", "lvhook/lv_assert_hook.c", "power_sleep.c", "power_state.c"]
NAMES = re.compile(r"panel_outputs|panel_restart_planned")


def run(command, directory):
    return subprocess.run(command, cwd=directory, capture_output=True, text=True, check=False)


def verdict(file, text, scratch, label):
    """True when a test fails on `text`, False when both pass, None when it does not build."""
    directory = Path(scratch, label)
    directory.mkdir()
    sources = {PANEL_SOURCE: MAIN / "panel_outputs.c", PARSER_SOURCE: BOARD_IO / "board_io_out.c"}
    if file == TOKENS_SOURCE:   # the parser's quoted include finds the header beside it first, so a copy sits with the broken one
        (directory / file.name).write_text(text, encoding="utf-8")
        file, text = PARSER_SOURCE, PARSER_SOURCE.read_text(encoding="utf-8")
    sources[file] = directory / file.name
    sources[file].write_text(text, encoding="utf-8")
    tests = [
        (TEST / "test_panel_outputs.c", [sources[PANEL_SOURCE], sources[PARSER_SOURCE]]),
        (BOARD_IO / "test" / "test_board_io_out.c", [sources[PARSER_SOURCE]]),
    ]
    red = False
    for index, (test, units) in enumerate(tests):
        binary = directory / f"test{index}"
        build = run(["cc", "-Wall", "-Wextra", "-o", str(binary), str(test), *map(str, units), "-I", str(MAIN),
                     "-I", str(BOARD_IO / "include"), "-I", str(BOARD_IO), "-I", str(SHIM)], TEST)
        if build.returncode:
            return None
        red |= run([str(binary)], directory).returncode != 0
    return red


def fault_path_hits(root):
    return [name for name in FAULT_PATHS if NAMES.search((root / name).read_text(encoding="utf-8"))]


def main():
    if len(sys.argv) != 1:
        print(__doc__)
        sys.exit(0 if sys.argv[1] in ("-h", "--help") else 2)
    originals = {file: file.read_text(encoding="utf-8") for file in (PANEL_SOURCE, PARSER_SOURCE, TOKENS_SOURCE)}
    bad = 0
    with tempfile.TemporaryDirectory() as scratch:
        if verdict(PANEL_SOURCE, originals[PANEL_SOURCE], scratch, "original") is not False:
            sys.exit("the tests are not green on the unbroken sources")
        texts = [originals[file].replace(old, new) if originals[file].count(old) == 1 else None for file, _, old, new in MUTANTS]
        with ThreadPoolExecutor(max_workers=4) as pool:
            verdicts = list(pool.map(lambda item: None if item[1] is None else verdict(MUTANTS[item[0]][0], item[1], scratch, f"mutant{item[0]}"),
                                     enumerate(texts)))
        for (file, rule, old, _), text, found in zip(MUTANTS, texts, verdicts):
            if text is None:
                print(f"BROKEN MUTATION  {rule}: the text occurs {originals[file].count(old)} times")
            else:
                print({True: "red      ", False: "NOT RED  ", None: "BROKEN MUTATION  "}[found] + rule)
            bad += found is not True
        hits = fault_path_hits(MAIN)
        print("red      " if not hits else "NOT GREEN ", "no fault path names an output", hits or "")
        bad += bool(hits)
        planted = Path(scratch, "planted")
        (planted / "lvhook").mkdir(parents=True)
        for name in FAULT_PATHS:
            (planted / name).write_text((MAIN / name).read_text(encoding="utf-8"), encoding="utf-8")
        (planted / "crash_report.c").write_text("void f(void) { panel_restart_planned(); }\n", encoding="utf-8")
        caught = fault_path_hits(planted) == ["crash_report.c"]
        print("red      " if caught else "NOT RED  ", "a planted call in crash_report.c is found")
        bad += not caught
    print(f"{len(MUTANTS) + 2 - bad} of {len(MUTANTS) + 2} checks as wanted")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
