#!/usr/bin/env python3
"""A knob's full sweep by height fits every shipped display, both sides of every boards/ board with an id; none found fails (@req UI-68)."""
import glob
import os
import subprocess
import sys
import tempfile

import yaml

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.join(HERE, "..", "..", "lumilang-engine")   # its host/test/test_lumilang_drag.c, the drag maths' test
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
with tempfile.TemporaryDirectory(prefix="drag-boards-") as scratch:
    program = os.path.join(scratch, "test_lumilang_drag")
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-o", program, os.path.join(ENGINE, "host", "test", "test_lumilang_drag.c"),
                    *(f"-I{os.path.join(ENGINE, 'lumilang', part)}" for part in ("engine", "include")), "-lm"], check=True)
    out = subprocess.run([program, *heights], capture_output=True, text=True)
print("\n".join(line for line in out.stdout.splitlines() if "FAIL" in line or "px high" in line or "check(s)" in line))
if out.returncode:
    print(out.stderr, end="")
sys.exit(out.returncode)
