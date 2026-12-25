#!/usr/bin/env python3
"""Build and run test_panel_globals.c: the globals' injector on a fake clock, a fake cell and fake system figures
(UI-89, HA-40, UI-125, UI-164); then test_panel_time.c: the clock taking the server's time (HA-40).

    python3 panel/test/test_panel_globals.py

Hands the test globals.json's time, battery and system keys, so the firmware's tables are held to the published contract.

@req UI-89
@req UI-125
@req UI-164
@req HA-40
"""

import json
import os
import sys
from pathlib import Path

from lumilang_cc import run

CONTRACT = Path(__file__).resolve().parents[2] / "lumilang-tools" / "packages" / "lumilangcheck" / "globals.json"

if __name__ == "__main__":
    contract = json.loads(CONTRACT.read_text())["keys"]
    keys = {name: ",".join(key for key, entry in contract.items() if entry["contract"] == name) for name in ("time", "battery", "system")}
    globals_failed = run("test_panel_globals", __doc__, env={**os.environ, "GLOBALS_KEYS": keys["time"], "BATTERY_KEYS": keys["battery"],
                                                             "SYSTEM_KEYS": keys["system"], "TZ": "UTC"}, records=True)
    sys.exit(globals_failed or run("test_panel_time", __doc__, env={**os.environ, "TZ": "UTC"}, records=True))
