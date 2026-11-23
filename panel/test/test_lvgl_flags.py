#!/usr/bin/env python3
"""test_lvgl_flags - each LVGL capability flag is held by its own cases of test_lvgl_paths.

    python3 panel/test/test_lvgl_flags.py

Builds the host LVGL once with each PANEL_LVGL_<FLAG> alone off (panel/BUILD-FLAGS.md) and fails unless every case labelled with
that flag fails and every other case still draws its golden. Exit 0 passed, 1 failed, 2 could not run. @req UI-180
"""
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

NO_CASES = {"IMAGE_CACHE"}   # cuts no drawn pixel, so no case fails with it off
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent.parent / "plugin" / "host"))
import harness  # noqa: E402


def paths_off(flag):
    """{case label: set of outcomes} of test_lvgl_paths with `flag` alone off, or None for a build that did not run."""
    environment = {**os.environ, f"PANEL_LVGL_{flag}": "0"}
    run = subprocess.run([sys.executable, str(HERE / "test_lvgl_patches.py"), "--paths"], capture_output=True, text=True, env=environment)
    if run.returncode == 2:
        print(run.stderr + run.stdout, file=sys.stderr)
        return None
    outcomes = {}
    for line in run.stdout.splitlines():
        found = re.match(r"(ok|FAIL)\s+\[(\w+)\]", line)
        if found:
            outcomes.setdefault(found.group(2), set()).add(found.group(1))
    return outcomes


def main():
    status = 0
    with ThreadPoolExecutor(max_workers=2) as pool:   # each variant has its own objects and program (harness.py's suffix)
        results = list(pool.map(paths_off, harness.LV_CAPABILITIES))
    for flag, outcomes in zip(harness.LV_CAPABILITIES, results):
        if outcomes is None:
            return 2
        wrong = [f"{label}: {sorted(seen)}" for label, seen in outcomes.items() if seen != ({"FAIL"} if flag in label.split("+") else {"ok"})]
        if not any(flag in label.split("+") for label in outcomes) and flag not in NO_CASES:
            wrong.append("no case carries this flag")
        print(f"{'FAIL' if wrong else 'ok  '}  PANEL_LVGL_{flag} off: its cases fail, the others draw" + "".join(f"\n      {line}" for line in wrong))
        status |= bool(wrong)
    return status


if __name__ == "__main__":
    sys.exit(main())
