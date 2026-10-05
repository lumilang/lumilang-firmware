#!/usr/bin/env python3
"""Build and run test_panel_globals.c: the time globals' injector on a fake clock (UI-89, HA-40).

    python3 panel/test/test_panel_globals.py

Hands the test globals.json's time keys, so the firmware's table is held to the published contract.

@req UI-89
"""

import json
import os
import sys
from pathlib import Path

from lumilang_cc import run

CONTRACT = Path(__file__).resolve().parents[2] / "lumilang-tools" / "packages" / "lumilangcheck" / "globals.json"

if __name__ == "__main__":
    keys = [k for k, s in json.loads(CONTRACT.read_text())["keys"].items() if s["contract"] == "time"]
    sys.exit(run("test_panel_globals", __doc__, env={**os.environ, "GLOBALS_KEYS": ",".join(keys), "TZ": "UTC"}))
