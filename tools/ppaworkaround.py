#!/usr/bin/env python3
"""ppaworkaround — the PPA workaround for esp-idf#19096 may not outlive its reason (display-fleet#2662).

@req HW-93

    ppaworkaround check      fails after EXPIRES, when the pinned ESP-IDF is not the one known to lack 469aa16c3,
                             or when a site lost its WORKAROUND(esp-idf#19096) marker
    ppaworkaround selftest   shows each of those failing

469aa16c3 is in ESP-IDF master, v6.0 and v5.4 but not v6.1; the configure-time patch warns when the tree already has it.
Move EXPIRES only after reading esp-idf#19096 again, and say why in the commit.
"""
import datetime
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MARKER = "WORKAROUND(esp-idf#19096)"
EXPIRES = datetime.date(2026, 12, 1)
KNOWN_WITHOUT_FIX = ("v6.1",)
SITES = ("components/board_io/board_io_dsi.c", "components/board_io/board_io_orient.c", "components/board_io/include/board_io_orient.h",
         "components/board_io/CMakeLists.txt", "components/board_io/patches/0001-esp-idf-ppa-srm-quarter-turn-fifo-workaround.patch",
         "panel/main/ctrl_channel.c", "panel/main/panel_display.c")


def faults(today, idf_describe, texts):
    found = []
    if today > EXPIRES:
        found.append(f"expired {EXPIRES}: does ESP-IDF contain 469aa16c3 now? remove the workaround (display-fleet#2662) or move EXPIRES with a reason")
    if idf_describe not in KNOWN_WITHOUT_FIX:
        found.append(f"the ESP-IDF pin is {idf_describe}, not one of {KNOWN_WITHOUT_FIX}: if it contains 469aa16c3 remove the workaround, else add it here")
    found += [f"{site} lost its {MARKER} marker" for site in SITES if MARKER not in texts.get(site, "")]
    return found


def read_pin():
    text = (ROOT / "k8s/esp32-lab/idf-image.yml").read_text()
    return re.search(r"^idf_describe:\s*(\S+)", text, re.M).group(1)


def check():
    texts = {site: (ROOT / site).read_text() for site in SITES}
    found = faults(datetime.date.today(), read_pin(), texts)
    for line in found:
        print("ppaworkaround:", line)
    print("ppaworkaround: ok" if not found else f"ppaworkaround: {len(found)} finding(s)")
    return 1 if found else 0


def selftest():
    texts = {site: MARKER for site in SITES}
    good = faults(EXPIRES, "v6.1", texts)
    late = faults(EXPIRES + datetime.timedelta(days=1), "v6.1", texts)
    moved = faults(EXPIRES, "v6.2", texts)
    bare = faults(EXPIRES, "v6.1", {**texts, SITES[0]: ""})
    if good or not late or not moved or not bare:
        print("ppaworkaround selftest: a failing case passed, or a good one failed:", good, late, moved, bare)
        return 1
    print("ppaworkaround selftest: expiry, pin change and a lost marker each fail")
    return 0


if __name__ == "__main__":
    command = sys.argv[1] if len(sys.argv) > 1 else ""
    sys.exit({"check": check, "selftest": selftest}.get(command, lambda: print(__doc__) or 2)())
