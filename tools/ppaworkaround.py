#!/usr/bin/env python3
"""ppaworkaround — the PPA workaround for esp-idf#19096 may not outlive its reason (display-fleet#2662).

@req HW-93

    ppaworkaround check      fails after EXPIRES, when the pinned ESP-IDF is not the one the sites were last read against,
                             when a site lost its WORKAROUND(esp-idf#19096) marker, or when the build no longer patches the driver
    ppaworkaround selftest   shows each of those failing
    ppaworkaround patch FROM TO  writes IDF's ppa_srm.c with output block rearrangement also off where a job's last 64 px column is
                             under 8 px wide; fails where its one call moved. Every esp32p4 build compiles that copy
                             (components/board_io/CMakeLists.txt)

ESP-IDF v6.1.1 carries 469aa16c3, yet a Tab5 still loses the end of jobs with a 6 or 7 px last column that run with output block
rearrangement on, so the build switches it off for them; that, the job timeout and the recovery stay until ESP-IDF ships a fix.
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
BUILD_FILE = "components/board_io/CMakeLists.txt"
SITES = ("components/board_io/board_io_dsi.c", BUILD_FILE,
         "panel/main/ctrl_channel.c", "panel/main/panel_display.c")


# ppa_srm.c's one write of the rearrangement bypass, and what the build compiles instead (display-fleet#2662).
BYPASS_CALL = "ppa_ll_srm_bypass_mb_order(platform->hal.dev, bypass_mb_order);"
BYPASS_NARROW = "ppa_ll_srm_bypass_mb_order(platform->hal.dev, bypass_mb_order || w_left < 8);"
BUILD_STEP = 'ppaworkaround.py" patch'


def patched(source):
    """`source` with the bypass also on where the last 64 px column is under 8 px wide; None unless it has exactly the one known call."""
    if source.count("ppa_ll_srm_bypass_mb_order(") != 1 or BYPASS_CALL not in source:
        return None
    return source.replace(BYPASS_CALL, BYPASS_NARROW)


def patch(source_path, copy_path):
    copy = patched(Path(source_path).read_text())
    if copy is None:
        print(f"ppaworkaround: {source_path} no longer calls the bypass as read; read it again before building")
        return 1
    target = Path(copy_path)
    if not target.exists() or target.read_text() != copy:   # an unchanged copy keeps its time, so nothing recompiles
        target.write_text(copy)
    return 0


def faults(today, idf_describe, texts):
    found = []
    if today > EXPIRES:
        found.append(f"expired {EXPIRES}: has a Tab5 soak on ESP-IDF v6.1.1 lost an end? remove the workaround (display-fleet#2662) or move EXPIRES with a reason")
    if idf_describe not in KNOWN_PIN:
        found.append(f"the ESP-IDF pin is {idf_describe}, not one of {KNOWN_PIN}: read esp-idf#19096 and #19108 again, then add it here")
    found += [f"{site} lost its {MARKER} marker" for site in SITES if MARKER not in texts.get(site, "")]
    if BUILD_STEP not in texts.get(BUILD_FILE, ""):
        found.append(f"{BUILD_FILE} no longer compiles the patched ppa_srm.c")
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
    texts[BUILD_FILE] = MARKER + BUILD_STEP
    forced = patched(f"    {BYPASS_CALL}\n")
    if forced != f"    {BYPASS_NARROW}\n" or patched(BYPASS_CALL * 2) or patched(forced) or patched(""):
        print("ppaworkaround selftest: the bypass was patched wrongly")
        return 1
    good = faults(EXPIRES, "v6.1.1", texts)
    late = faults(EXPIRES + datetime.timedelta(days=1), "v6.1.1", texts)
    moved = faults(EXPIRES, "v6.2", texts)
    bare = faults(EXPIRES, "v6.1.1", {**texts, SITES[0]: ""})
    unpatched = faults(EXPIRES, "v6.1.1", {**texts, BUILD_FILE: MARKER})
    if good or not late or not moved or not bare or not unpatched:
        print("ppaworkaround selftest: a failing case passed, or a good one failed:", good, late, moved, bare, unpatched)
        return 1
    print("ppaworkaround selftest: expiry, pin change, a lost marker and a lost build step each fail")
    return 0


if __name__ == "__main__":
    command = sys.argv[1] if len(sys.argv) > 1 else ""
    if command == "patch" and len(sys.argv) == 4:
        sys.exit(patch(sys.argv[2], sys.argv[3]))
    if command in ("-h", "--help"):
        sys.exit(print(__doc__))
    sys.exit({"check": check, "selftest": selftest}.get(command, lambda: print(__doc__) or 2)())
