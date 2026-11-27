#!/usr/bin/env python3
"""Build and run test_control_announce.c: ctrl_caps() keeps every LumiLang entry, both ports, `ble` and `bundle` for any list length.

    python3 panel/test/test_control_announce.py [path to a ctrl_channel.c]    build and run (default: the panel's)

The function is cut out of ctrl_channel.c, which needs LVGL and the IDF to build whole. Exits non-zero on any miss.

@req DEV-18
@req HW-58
@req PLG-109
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CC only

CUT = re.compile(r"__attribute__\(\(weak\)\) int panel_ports_count.*?const char \*ctrl_caps\(void\)\n\{.*?\n\}\n", re.S)
CAPS_HEADER = ROOT / "lumilang" / "engine" / "lumilang_caps.h"


def lists():
    """The LumiLang lists the images carry, and one past the longest, as arrays of names."""
    built = [json.loads(match.group(1).encode().decode("unicode_escape")) for match in
             re.finditer(r'#define LUMILANG_CAPS\w* "(.*)"', CAPS_HEADER.read_text())]
    return [[], ["drag"], *built, built[-1] + ["z" * 40]]


def main():
    source = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "panel" / "main" / "ctrl_channel.c")
    cut = CUT.search(source.read_text())
    if not cut:
        print(f"test_control_announce: ctrl_caps() not found in {source}")
        return 1
    scratch = Path(tempfile.mkdtemp(prefix="ctrl_caps-"))
    (scratch / "cut_announce.inc").write_text(cut.group(0))
    fails = 0
    for ble, bundle in (([], []), (["ble"], []), ([], ["bundle"]), (["ble"], ["bundle"])):   # bundle: PLG-126
        binary = scratch / f"test_control_announce{'_ble' if ble else ''}{'_bundle' if bundle else ''}"
        subprocess.run([harness.CC, "-Wall", "-Wextra", "-Werror", f"-I{scratch}", *(["-DWITH_BLE"] if ble else []),
                        f"-DPLUG_BUNDLE_OPENS={1 if bundle else 0}", "-o", str(binary), str(HERE / "test_control_announce.c")],
                       check=True)
        for names in lists():
            for ports, extra in (("iu", ["i2c", "uart"]), ("i", ["i2c"]), ("u", ["uart"]), ("", [])):
                sent = json.dumps(names, separators=(",", ":"))
                got = subprocess.run([str(binary), sent, ports], capture_output=True, text=True, check=True).stdout.strip()
                if json.loads(got) != names + extra + ble + bundle:
                    fails += 1
                    print(f"FAIL {len(sent)} B list, ports '{ports}', ble {bool(ble)}, bundle {bool(bundle)}: announce {len(got)} B is {got[-60:]}")
    print(f"test_control_announce: {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
