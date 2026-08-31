#!/usr/bin/env python3
# @req HW-1
"""
Checks on the generated board data.

These are the data-side counterpart to probe/test/test_logic.c, and they exist
for the same reason: several bugs that cost a flash cycle to find were visible
here the whole time. A rotation that a board file states and the generated
candidate does not carry. A backlight read from the slot the other bus uses.
A candidate whose pins were never filled in.
"""
import re
import subprocess
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
HDR = ROOT / "probe" / "main" / "board_profiles.h"

fails = []


def check(ok, what):
    if not ok:
        fails.append(what)


def candidates(text):
    """Parse PROBE_CANDIDATES rows: id, aliases, controller, bus, w, h, sig, data, dw, rot*3"""
    body = text.split("PROBE_CANDIDATES[] = {", 1)[1].split("\n};", 1)[0]
    rows = []
    for line in body.splitlines():
        m = re.match(r'\s*\{(".*?"), (".*?"), (".*?"), (\w+), (-?\d+), (-?\d+), '
                     r'\{([^}]*)\}, \{([^}]*)\}, (\d+), (\w+), (\w+), (\w+)\},', line)
        if m:
            rows.append({
                "id": m.group(1).strip('"'), "bus": m.group(4),
                "w": int(m.group(5)), "h": int(m.group(6)),
                "sig": [int(x) for x in m.group(7).split(",")],
                "data": [int(x) for x in m.group(8).split(",")],
                "dw": int(m.group(9)),
                "swap_xy": m.group(10) == "true",
                "mirror_x": m.group(11) == "true",
                "mirror_y": m.group(12) == "true",
            })
    return rows


def main():
    if not HDR.exists():
        print("board_profiles.h missing - run tools/boardgen.py")
        return 1
    text = HDR.read_text()

    # Regenerating must change nothing. A stale header means the firmware and
    # the board files disagree, which is invisible until hardware behaves oddly.
    r = subprocess.run([sys.executable, str(ROOT / "tools" / "boardgen.py"), "--check"],
                       capture_output=True, text=True)
    check(r.returncode == 0, "board_profiles.h is stale - run tools/boardgen.py")

    rows = candidates(text)
    check(len(rows) > 50, f"expected a corpus, found {len(rows)} candidates")

    for c in rows:
        check(len(c["sig"]) == 7, f"{c['id']}: sig must have 7 slots")
        check(len(c["data"]) == 16, f"{c['id']}: data must have 16 slots")
        check(c["dw"] <= 16, f"{c['id']}: data_width {c['dw']} exceeds the array")
        # Every declared data line must be a real pin.
        for i in range(c["dw"]):
            check(0 <= c["data"][i] <= 48,
                  f"{c['id']}: data[{i}] is {c['data'][i]}, not a GPIO")
        for v in c["sig"]:
            check(-2 <= v <= 48, f"{c['id']}: sig value {v} is not a pin or sentinel")
        # A parallel bus needs its width; an SPI one must not claim data lines.
        if c["bus"] == "BUS_I80":
            check(c["dw"] in (8, 16), f"{c['id']}: i80 width {c['dw']} is neither 8 nor 16")
        if c["bus"] == "BUS_SPI":
            check(c["dw"] == 0, f"{c['id']}: an SPI map should declare no data lines")

    # The rotation a board file states must survive into its candidate. This
    # is the bug that brought a panel up unrotated and underflowed the touch
    # coordinates.
    by_id = {c["id"]: c for c in rows}
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text())
        # Inert: commented out on purpose, so there is no candidate to check
        # it against and its absence is not a drift between the two.
        if not b or not b.get("id"):
            continue
        rot = (b.get("panel", {}) or {}).get("rotation", {}) or {}
        if not rot or b["id"] not in by_id:
            continue
        c = by_id[b["id"]]
        for k in ("swap_xy", "mirror_x", "mirror_y"):
            check(bool(rot.get(k)) == c[k],
                  f"{b['id']}: {k} is {rot.get(k)} in the board file "
                  f"and {c[k]} in the generated candidate")

    # The backlight slot differs by bus, and reading the wrong one meant every
    # SPI board drove its reset line instead.
    for path in sorted((ROOT / "boards").glob("*.yml")):
        b = yaml.safe_load(path.read_text())
        if not b or not b.get("id"):
            continue
        panel = b.get("panel", {}) or {}
        pins = panel.get("pins", {}) or {}
        if b["id"] not in by_id or "backlight" not in pins:
            continue
        c = by_id[b["id"]]
        # Mirrors pl_backlight_slot: the layout differs per bus and reading a
        # constant here was wrong twice.
        slot = {"BUS_SPI": 6, "BUS_RGB": 4}.get(c["bus"], 5)
        want = pins["backlight"]
        want = -1 if want in ("none", None) else (-1 if want == "unknown" else want)
        check(c["sig"][slot] == want,
              f"{b['id']}: backlight is {want} in the board file but "
              f"sig[{slot}] is {c['sig'][slot]}")

    if fails:
        print(f"{len(fails)} problem(s):")
        for f in fails:
            print("  -", f)
        return 1
    print(f"board data ok - {len(rows)} candidates checked")
    return 0


if __name__ == "__main__":
    sys.exit(main())
