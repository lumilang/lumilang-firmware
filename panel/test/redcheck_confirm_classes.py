#!/usr/bin/env python3
"""
redcheck_confirm_classes - each rule of HW-143 has a mutant, and the host tests go red on it.

Rewrites panel/main/screen_confirm.c, panel_setup.c and setup_fields.inc one mutation at a time and puts them back; not in CI.
Run it from anywhere: python3 panel/test/redcheck_confirm_classes.py [--list]

@req HW-143
"""
import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CONFIRM = ROOT / "panel/main/screen_confirm.c"
SETUP = ROOT / "panel/main/panel_setup.c"
TABLE = ROOT / "panel/main/setup_fields.inc"

MUTANTS = [
    ("the digest hashes every field", CONFIRM,
     "(whole || panel_setup_key_confirms(key)) && at <= length", "(whole || true) && at <= length"),
    ("a space no longer ends the last word", CONFIRM,
     "(uint8_t) (at < length ? word[at] : ' ')", "(uint8_t) word[at]"),
    ("the digest hashes no field that asks", CONFIRM,
     "(whole || panel_setup_key_confirms(key)) && at <= length", "(whole || !panel_setup_key_confirms(key)) && at <= length"),
    ("a proposal always asks", CONFIRM,
     "bool asks = changes_stored(config, false);", "bool asks = changes_stored(config, false) || true;"),
    ("a proposal never asks", CONFIRM,
     "bool asks = changes_stored(config, false);", "bool asks = changes_stored(config, false) && false;"),
    ("the same line sent again on trial counts as a failed boot", CONFIRM,
     "pending && !live && !changes_stored(config, true)", "false"),
    ("any line on trial starts its boots again", CONFIRM,
     "pending && !live && !changes_stored(config, true)", "pending && !live"),
    ("a restore always asks", CONFIRM,
     "!skipped && restore_asks();", "!skipped && (restore_asks() || true);"),
    ("a restore never asks", CONFIRM,
     "!skipped && restore_asks();", "!skipped && restore_asks() && false;"),
    ("nothing stored does not ask", CONFIRM,
     "return !loaded_digest(panel_config_load, before, whole) || !line_digest(config, after, whole) ||", "return loaded_digest(panel_config_load, before, whole) && line_digest(config, after, whole) &&"),
    ("an unknown key does not ask", SETUP,
     "return !field || field->confirm;", "return field && field->confirm;"),
    ("no key keeps a later change", CONFIRM,
     "bool button = ask->later && !ask->fitting;", "bool button = false;"),
    ("a key keeps a fitting test", CONFIRM,
     "bool button = ask->later && !ask->fitting;", "bool button = ask->later;"),
    ("a button is reported as keys", CONFIRM,
     "ask->input = button ? CONFIRM_BUTTON : ask->input;", "ask->input = ask->input;"),
    ("an install is later", CONFIRM,
     'sizeof(kept)) && strcmp(source, "install") &&', "sizeof(kept)) && 1 &&"),
    ("the page's install is later", CONFIRM,
     'strcmp(source, "page") &&', "1 &&"),
    ("a probe's install is later", CONFIRM,
     'strcmp(source, "probe");', "1;"),
    ("a test with no trial is later", CONFIRM,
     "return source[0] && panel_nvs_text_get", "return panel_nvs_text_get"),
    ("a first setup is later", CONFIRM,
     'source[0] && panel_nvs_text_get(TRIAL, "kept", kept, sizeof(kept)) &&',
     'source[0] && (panel_nvs_text_get(TRIAL, "kept", kept, sizeof(kept)) || 1) &&'),
    ("a display pin is free", TABLE,
     'SETUP_FIELD(SETUP_CONFIRM, "sig"', 'SETUP_FIELD(SETUP_FREE, "sig"'),
    ("a battery pin asks", TABLE,
     'SETUP_FIELD(SETUP_FREE, "batt"', 'SETUP_FIELD(SETUP_CONFIRM, "batt"'),
]

COMMANDS = [
    "cd panel/test && cc -Wall -Wextra -Werror -o /tmp/redcheck_screen_confirm test_screen_confirm.c -I../main -I../../components/board_io/include -I../../plugin/host/shim -lm "
    "&& /tmp/redcheck_screen_confirm",
    "H=plugin/host; F=components/board_fp; cd panel/test && cc -Wall -Wextra -Werror -pthread -o /tmp/redcheck_setup_door test_setup_door.c "
    "../../components/board_io/board_io_st7701.c ../main/pixel_fix.c ../main/pixel_strips.c ../main/row_stretch.c "
    "../../components/board_io/board_io_orient.c ../../components/board_io/board_io_power.c ../main/wake_line.c ../components/hex_text/hex_text.c -I../components/hex_text/include ../../components/board_io/board_io_wake.c "
    "../../components/board_io/board_io_out.c ../../components/board_io/board_io_part.c ../main/part_attach.c "
    "../../$H/fakes/fake_cap_keep.c ../../$H/platform/fake_uart.c ../../$H/core/host_shim.c ../../$H/core/host_tasks.c "
    "../../$F/bfp_core.c -I../../$H/shim -I../../$H/core -I../../$H/fakes -I../../$H/platform -I../main "
    "-I../../$F/include -I../../components/board_io/include -I../components/plug/include -I../../plugin/caps/cap_keep/include "
    "-I../../plugin/caps/cap_secret/include ../../plugin/caps/cap_secret/cap_secret.c -DCONFIG_BOARD_IO_ST7701_MIXED_BUS=1 && /tmp/redcheck_setup_door",
]


def red():
    """Whether any host test fails: a build error does not count as red."""
    for command in COMMANDS:
        built = subprocess.run(command, shell=True, cwd=ROOT, capture_output=True, text=True)
        if "error:" in built.stderr or "error:" in built.stdout:
            return None
        if built.returncode != 0:
            return True
    return False


def main():
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    parser.add_argument("--list", action="store_true", help="print the mutants and run nothing")
    if parser.parse_args().list:
        print("\n".join(name for name, *_ in MUTANTS))
        return 0
    if red() is not False:
        print("the unmutated tree is not green")
        return 1
    caught = 0
    for name, path, old, new in MUTANTS:
        text = path.read_text()
        if text.count(old) != 1:
            print(f"MISSING  {name}: the line it mutates is gone")
            continue
        path.write_text(text.replace(old, new))
        try:
            verdict = red()
        finally:
            path.write_text(text)
        print(("caught   " if verdict else "SURVIVED " if verdict is False else "BROKEN   ") + name)
        caught += verdict is True
    print(f"{caught} of {len(MUTANTS)} mutants caught")
    return 0 if caught == len(MUTANTS) else 1


if __name__ == "__main__":
    sys.exit(main())
