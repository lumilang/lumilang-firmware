#!/usr/bin/env python3
"""The panel's screens at density 2 (the Android app's libpanel2x.so) are its density-1 screens at twice the pixels.

    python3 plugin/host/test_density_twice.py [--scenario FILE] [--out DIR]

Runs the scenario (scenarios/density-twice.yml) at density 1 and 2, then fails on a step whose widget box at 2x is not
twice its 1x box, or an announce whose display is not the document's size. Catches a screen that writes device pixels
into a document (the gesture handle) or lays out by LVGL's resolution (the display test, the board-settings check).
@req APP-3
"""
import argparse
import io
import json
import re
import sys
from contextlib import redirect_stderr
from pathlib import Path

HOST = Path(__file__).resolve().parent
sys.path.insert(0, str(HOST))
import harness   # noqa: E402
import scenario  # noqa: E402

TEXT_SLACK = 3   # a 2x face's line height is not exactly twice the 1x face's
BOX_SLACK = 2    # one document pixel: millimetres round once in device pixels, the class it catches is off by the box


def run_at(path, density, out):
    """The scenario at `density` into `out`; the announce's display it printed, or None."""
    text = Path(path).read_text()
    if not re.search(r"^  density: 1$", text, re.MULTILINE):
        sys.exit(f"test_density_twice: {path} states no `density: 1` under `panel:` to run at 2")
    copy = out / f"{Path(path).stem}-d{density}.yml"
    copy.write_text(text.replace("\n  density: 1\n", f"\n  density: {density}\n"))
    said = io.StringIO()
    with redirect_stderr(said):
        result = scenario.run(harness, str(copy), str(out / f"d{density}"))
    sys.stderr.write(said.getvalue())
    if result:
        sys.exit(f"test_density_twice: the scenario failed at density {density}")
    found = re.findall(r"^@@DISPLAY (\{.*\})$", said.getvalue(), re.MULTILINE)
    return json.loads(found[-1]) if found else None


def box_misses(one, two):
    """(step, widget, 1x box, 2x box) for every widget the 2x run does not draw at twice its 1x box."""
    misses = []
    for dump in sorted(one.glob("[0-9][0-9]-*.json")):
        first = json.loads(dump.read_text())["widgets"]
        second = json.loads((two / dump.name).read_text())["widgets"]
        if len(first) != len(second):
            misses.append((dump.stem, f"{len(first)} widgets at 1x, {len(second)} at 2x", None, None))
            continue
        for widget_one, widget_two in zip(first, second):
            if widget_one.get("hidden") or widget_two.get("hidden"):
                continue
            slack = TEXT_SLACK if widget_one.get("text") else BOX_SLACK
            if max(abs(widget_two[key] - 2 * widget_one[key]) for key in "xywh") > slack:
                misses.append((dump.stem, widget_one.get("name") or widget_one.get("type"),
                               [widget_one[key] for key in "xywh"], [widget_two[key] for key in "xywh"]))
    return misses


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--scenario", default=str(HOST / "scenarios" / "density-twice.yml"))
    parser.add_argument("--out", default="density-twice-out")
    arguments = parser.parse_args()
    out = Path(arguments.out)
    out.mkdir(parents=True, exist_ok=True)
    announced = {density: run_at(arguments.scenario, density, out) for density in (1, 2)}
    problems = [f"{step}: {name} is {box_two} at 2x, not twice {box_one}" if box_one else f"{step}: {name}"
                for step, name, box_one, box_two in box_misses(out / "d1", out / "d2")]
    compared = len(list((out / "d1").glob("[0-9][0-9]-*.json")))
    if not compared:
        problems.append("the 1x run wrote no step dump: nothing was compared")   # CI-14: an empty result is no pass
    if not announced[1] or not announced[2]:
        problems.append("no announce was printed: the scenario's image needs `ctrl: real`")
    elif (announced[2]["w"], announced[2]["h"]) != (announced[1]["w"], announced[1]["h"]):
        problems.append(f"the 2x panel announces {announced[2]['w']}x{announced[2]['h']}, "
                        f"not the document's {announced[1]['w']}x{announced[1]['h']}")
    for line in problems:
        print(f"test_density_twice: {line}")
    print(f"test_density_twice: {'FAIL' if problems else 'ok'} ({compared} steps compared)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
