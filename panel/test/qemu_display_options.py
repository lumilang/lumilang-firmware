#!/usr/bin/env python3
"""The Display screen's trial end to end in QEMU (UI-119): a CONFIRM option applied from the screen restarts into the glass's
confirmation, and kept, the display test opens once; a restart before the verdict reverts it and opens nothing; a FREE-only
change restarts straight into the test. Prints the LVGL pool the screen holds above the idle home screen.

    [SIM_TARGET=esp32c3-4mb] python3 panel/test/qemu_display_options.py [--no-build] [--from-test]

A tinylab boots it headlessly (taps through sim_control). Exit 0 passed, 1 failed.
@req UI-119
"""
import argparse
import json
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from qemu_screen_confirm import LINE, VERDICT, check, espsim, espsim_run, fails  # noqa: E402
from settings_pages import TILE, row  # noqa: E402

TEST_SCREEN = "display_test_field"
FROM_TEST = False   # --from-test: where the sheet does not fit the pool, the test's Settings control opens the screen


def names():
    return {widget["name"] for widget in espsim.fetch_tree()}


def health():
    said = espsim.ask("HEALTH", r"@@HEALTH \{[^\n]*\}", 10) or ""
    match = re.search(r"@@HEALTH (\{[^\n]*\})", said)
    return json.loads(match.group(1)) if match else {}


def settled(seconds=3):
    time.sleep(seconds)   # a pass of the UI loop and the overlay's deferred delete


def open_display():
    """Down from the top edge to the sheet and its Display row, or with FROM_TEST the test strip's Settings control."""
    if FROM_TEST:
        espsim.ask("DTEST align", r"@@(OK|ERR) DTEST", 10)
        settled()
        espsim_run("click", "display_test_settings")
    else:
        width, height = espsim.panel_size()
        off = espsim.log_size()
        espsim.send(f"SWIPE {width // 2} 1 {width // 2} {height * 3 // 4} 300")
        espsim.wait_for(r"@@SETTINGS", off, 10)
        espsim_run("click", TILE["display"])
        for words, prefix in (("Screen setup and tests", "disp_row"), ("Picture and touch options", "set_row")):
            settled(1)
            espsim_run("click", row(json.loads(espsim_run("tree", "--json")), words, prefix))
    settled()
    return "display_screen" in names()


def applied(option):
    """Picks `option` on an open screen and taps Apply; the console from then on, once the panel is back."""
    espsim_run("click", f"display_{option}")
    settled(1)
    espsim.scroll_into_view("display_apply")
    point = espsim.find_widget("display_apply")[1]
    off = espsim.log_size()
    espsim.send(f"TAP {point[0]} {point[1]}")   # Apply restarts the panel before the tap's release is said
    espsim.wait_for(r"@@READY", off, 120)
    return off


def set_up():
    off = espsim.log_size()
    espsim.send(LINE)
    espsim.wait_for(r'"t":"confirm","state":"asking"', off, 120)
    said = espsim.ask("screen keep", VERDICT, 10) or ""
    check('"state":"kept"' in said, "an spi board stored and kept on the bench")
    settled()


def pool():
    idle = health()
    check(open_display(), f"the {'test strip' if FROM_TEST else 'sheet'}'s Settings control opens the Display screen")
    shown = health()
    used = shown.get("lv_used", 0) - idle.get("lv_used", 0)
    print(f"  pool: idle lv_used {idle.get('lv_used')}, Display open {shown.get('lv_used')} (+{used}), lv_max {shown.get('lv_max')}, "
          f"lv_big {shown.get('lv_big')}, free internal {shown.get('heap_int')}")
    present = names()
    check({"display_mirror_x", "display_invert", "display_swap_bytes", "display_gap_x"} <= present and "display_bb" not in present,
          f"an spi board's controls, no rgb ones: {sorted(name for name in present if name.startswith('display_'))}")
    espsim_run("click", "display_close")
    settled()
    after = health()
    print(f"  pool after Close: lv_used {after.get('lv_used')}")


def kept_opens_test():
    open_display()
    off = applied("mirror_x")
    asking = espsim.wait_for(r'"t":"confirm","state":"asking"', off, 30)
    check(asking is not None, "a CONFIRM pick (mirror_x) restarts into the confirmation")
    settled()
    check(TEST_SCREEN not in names(), "the test waits for the verdict")
    said = espsim.ask("screen keep", VERDICT, 10) or ""
    settled()
    check('"state":"kept"' in said and TEST_SCREEN in names(), "kept, the display test opens once")
    off = espsim.log_size()
    espsim.send("restart")
    espsim.wait_for(r"@@READY", off, 120)
    settled()
    check(TEST_SCREEN not in names(), "dtest/resume was erased: the next boot opens nothing")


def restart_reverts():
    open_display()
    off = applied("mirror_y")
    espsim.wait_for(r'"t":"confirm","state":"asking"', off, 30)
    off = espsim.log_size()
    espsim.send("restart")
    said = espsim.wait_for(VERDICT, off, 120) or ""
    espsim.wait_for(r"@@READY", espsim.log_size(), 120)
    settled()
    check('"reason":"restarted"' in said and '"back_on":"qemu"' in said and TEST_SCREEN not in names(),
          "a restart before the verdict reverts to the kept board and opens no test")


def free_opens_test():
    open_display()
    off = applied("invert")
    settled()
    since = espsim.log_since(off)
    check('"state":"asking"' not in since and TEST_SCREEN in names(), "a FREE-only pick (invert) restarts into the test, nothing asked")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--from-test", action="store_true", help="open the screen from the display test's strip, not the sheet")
    args = parser.parse_args()
    global FROM_TEST
    FROM_TEST = args.from_test
    if not args.no_build:
        espsim_run("build")
    espsim.blank_nvs()
    espsim_run("restart")
    espsim_run("wait-boot", "--timeout", "120")
    set_up()
    pool()
    kept_opens_test()
    restart_reverts()
    free_opens_test()
    espsim_run("stop")
    print("qemu_display_options: " + ("FAILED: " + "; ".join(fails) if fails else "ok"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
