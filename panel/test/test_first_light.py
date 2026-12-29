#!/usr/bin/env python3
"""The backlight comes on after the first frame is drawn, never before. @req UI-210

    python3 panel/test/test_first_light.py

board_first_screen is compiled only for a board (not PANEL_SIM), so no host build runs it: the order is read from its source.
Every light it switches on goes through light_after_frame, which draws a frame synchronously (lumilang_refresh_now) first,
except on an e-paper: it keeps its image with no light, each flush is a visible refresh, and its one frame is LVGL's own
(test_epd_frame.py's key burst counts the flushes of the first step: a second one is red).
"""
import pathlib
import re
import sys

SRC = pathlib.Path(__file__).resolve().parents[1] / "main" / "main.c"


def body(text, name):
    start = text.find(f"static void {name}(void)")
    return "" if start < 0 else text[text.index("{", start):text.index("\n}\n", start)]


def main():
    text = SRC.read_text()
    first, helper = body(text, "board_first_screen"), body(text, "light_after_frame")
    failures = []
    if "panel_display_backlight(true)" in first:
        failures.append("board_first_screen lights the glass itself, before LVGL has drawn the first frame")
    if len(re.findall(r"light_after_frame\(\)", first)) != 2:
        failures.append("both of board_first_screen's lights (boot screen, first screen) go through light_after_frame")
    if not re.search(r"if \(!panel_display_is_epd\(\)\) lumilang_refresh_now\(\);\s+panel_display_backlight\(true\);", helper):
        failures.append("light_after_frame draws a frame with lumilang_refresh_now() (not on an e-paper) and then switches the light on")
    for line in failures:
        print("FAIL ", line)
    print(f"first light: {2 + 1 - len(failures)} of 3 checks held")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
