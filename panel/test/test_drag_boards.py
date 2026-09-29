#!/usr/bin/env python3
"""A knob's full sweep by height fits every shipped display, both sides of every boards/ board with an id; none found fails (@req UI-68)."""
import glob
import os
import subprocess
import sys

import yaml

HERE = os.path.dirname(os.path.abspath(__file__))
boards = {}
for path in sorted(glob.glob(os.path.join(HERE, "..", "..", "boards", "*.yml"))):
    with open(path) as f:
        doc = yaml.safe_load(f)
    if isinstance(doc, dict) and "id" in doc:
        boards[doc["id"]] = (doc["panel"]["width"], doc["panel"]["height"])
if not boards:
    sys.exit("FAIL: no board with an id in boards/")
print("boards: " + ", ".join("%s %dx%d" % (k, *v) for k, v in boards.items()))
heights = sorted({str(d) for wh in boards.values() for d in wh})
out = subprocess.run([os.path.join(HERE, "test_lumilang_drag"), *heights], capture_output=True, text=True)
print("\n".join(l for l in out.stdout.splitlines() if "FAIL" in l or "px high" in l or "check(s)" in l))
if out.returncode:
    print(out.stderr, end="")
sys.exit(out.returncode)
