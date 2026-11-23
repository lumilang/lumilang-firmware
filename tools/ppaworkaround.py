#!/usr/bin/env python3
"""ppaworkaround — the PPA workaround for esp-idf#19096 may not outlive its reason (display-fleet#2662).

@req HW-93

    ppaworkaround check      fails after EXPIRES, when the pinned ESP-IDF is not the one the sites were last read against,
                             or when a site lost its WORKAROUND(esp-idf#19096) marker
    ppaworkaround selftest   shows each of those failing

ESP-IDF v6.1.1 carries 469aa16c3, so the configure-time patch is gone; the guard, the job timeout and the recovery stay until a Tab5
soak on v6.1.1 loses no end (a job with a last unit equal to the FIFO was lost under the patched v6.1).
Move EXPIRES or KNOWN_PIN only after reading esp-idf#19096 and #19108 again, and say why in the commit.
"""
import datetime
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MARKER = "WORKAROUND(esp-idf#19096)"
EXPIRES = datetime.date(2027, 3, 1)
KNOWN_PIN = ("v6.1.1",)
SITES = ("components/board_io/board_io_dsi.c", "components/board_io/board_io_orient.c", "components/board_io/include/board_io_orient.h",
         "components/board_io/CMakeLists.txt",
         "panel/main/ctrl_channel.c", "panel/main/panel_display.c")


def faults(today, idf_describe, texts):
    found = []
    if today > EXPIRES:
        found.append(f"expired {EXPIRES}: has a Tab5 soak on ESP-IDF v6.1.1 lost an end? remove the workaround (display-fleet#2662) or move EXPIRES with a reason")
    if idf_describe not in KNOWN_PIN:
        found.append(f"the ESP-IDF pin is {idf_describe}, not one of {KNOWN_PIN}: read esp-idf#19096 and #19108 again, then add it here")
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
    good = faults(EXPIRES, "v6.1.1", texts)
    late = faults(EXPIRES + datetime.timedelta(days=1), "v6.1.1", texts)
    moved = faults(EXPIRES, "v6.2", texts)
    bare = faults(EXPIRES, "v6.1.1", {**texts, SITES[0]: ""})
    if good or not late or not moved or not bare:
        print("ppaworkaround selftest: a failing case passed, or a good one failed:", good, late, moved, bare)
        return 1
    print("ppaworkaround selftest: expiry, pin change and a lost marker each fail")
    return 0


if __name__ == "__main__":
    command = sys.argv[1] if len(sys.argv) > 1 else ""
    sys.exit({"check": check, "selftest": selftest}.get(command, lambda: print(__doc__) or 2)())
