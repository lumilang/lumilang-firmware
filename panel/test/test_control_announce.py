#!/usr/bin/env python3
"""Build and run test_control_announce.c: ctrl_caps() keeps every LumiLang entry, both ports, `ble`, `bundle`, `doc_bundle` and `python-net`
(only beside `python`) for any list length.

    python3 panel/test/test_control_announce.py [path to a ctrl_channel.c]    build and run (default: the panel's)

The function is cut out of ctrl_channel.c, which needs LVGL and the IDF to build whole. Exits non-zero on any miss.

@req DEV-18
@req HW-58
@req PLG-109
@req PLG-124
@req PLG-126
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
UNSERVED = re.findall(r'"([a-z0-9_]+)"', re.search(r"unserved\[\] = \{([^}]*)\}", (ROOT / "panel" / "main" / "ctrl_channel.c").read_text())[1])


def lists():
    """The LumiLang lists the images carry, and one past the longest, as arrays of names."""
    built = [json.loads(match.group(1).encode().decode("unicode_escape")) for match in
             re.finditer(r'#define LUMILANG_CAPS\w* "(.*)"', CAPS_HEADER.read_text())]
    return [[], ["drag"], [UNSERVED[0]], ["drag", UNSERVED[0]], *built, built[-1] + ["z" * 40]]


def misses(scratch, ble, python, bundle):
    """Builds the announce for an image with or without cap_ble and the session worker, and a store that offers bundles; the lists it gets wrong."""
    binary = scratch / f"test_control_announce{'_ble' if ble else ''}{'_python' if python else ''}{'_bundle' if bundle else ''}"
    flags = [*(["-DWITH_BLE"] if ble else []), *(["-DWITH_PYTHON"] if python else []),
             f"-DPLUG_BUNDLE_OPENS={1 if bundle else 0}"]
    subprocess.run([harness.CC, "-Wall", "-Wextra", "-Werror", f"-I{scratch}", *flags,
                    "-o", str(binary), str(HERE / "test_control_announce.c")], check=True)
    fails = 0
    for names in lists():
        network = ["python-net"] if python and "python" in names else []
        for ports, extra in (("iu", ["i2c", "uart"]), ("i", ["i2c"]), ("u", ["uart"]), ("", [])):
            sent = json.dumps(names, separators=(",", ":"))
            got = subprocess.run([str(binary), sent, ports], capture_output=True, text=True, check=True).stdout.strip()
            if json.loads(got) != [name for name in names if name not in UNSERVED] + extra + ble + bundle + network:
                fails += 1
                print(f"FAIL {len(sent)} B list, ports '{ports}', ble {bool(ble)}, python {python}, bundle {bool(bundle)}: "
                      f"announce {len(got)} B is {got[-60:]}")
    return fails


def main():
    source = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "panel" / "main" / "ctrl_channel.c")
    cut = CUT.search(source.read_text())
    if not cut:
        print(f"test_control_announce: ctrl_caps() not found in {source}")
        return 1
    scratch = Path(tempfile.mkdtemp(prefix="ctrl_caps-"))
    (scratch / "cut_announce.inc").write_text(cut.group(0))
    fails = sum(misses(scratch, ble, python, bundle) for ble in ([], ["ble"]) for python in (False, True)
                for bundle in ([], ["bundle", "doc_bundle"]))
    print(f"test_control_announce: {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
