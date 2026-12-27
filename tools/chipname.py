#!/usr/bin/env python3
"""@req HW-275. The chip name a firmware emits, held to what the flashing page and the board catalogue call that chip.

A panel image used to name the four chips a hand-written conditional had a row for and print `unknown` for the rest, so every
P4, C6, C2 and H2 board told the page a word instead of its chip. The name now comes from the target the image was built for
(bfp_chip_key_json), which is exact for every chip; this check holds the table panel/test/test_setup_door.c walks against the
targets CI builds, the page's chip families, the catalogue's spellings, and the rule that nobody else spells a chip name.

usage: chipname.py check      # exits 1 and names each problem
       chipname.py selftest   # every planted fault this check must catch
       chipname.py names      # the derived name per target the firmware builds for
"""

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

DOOR_TEST = ROOT / "panel" / "test" / "test_setup_door.c"
DERIVATION = ROOT / "components" / "board_fp" / "bfp_core.c"
# Where a chip name may not be spelled: only board_fp derives one, so a second speller cannot drift from the first.
NAME_FREE_TREES = ("panel/main", "panel/components", "probe/main", "components")


def expected_names(text=None):
    """The target -> name table panel/test/test_setup_door.c walks."""
    text = DOOR_TEST.read_text() if text is None else text
    block = re.search(r"CHIP_NAMES\[\] = \{(.*?)\n\};", text, re.S)
    if not block:
        return {}, ["%s: no CHIP_NAMES[] table to read" % DOOR_TEST.relative_to(ROOT)]
    rows = re.findall(r'\{"([a-z0-9]+)",\s*"([A-Z0-9-]+)"\}', block.group(1))
    names, problems = {}, []
    for target, name in rows:
        if target in names:
            problems.append("%s: the table names %s twice" % (DOOR_TEST.relative_to(ROOT), target))
        names[target] = name
    return names, problems


def built_targets():
    """Every target the firmware builds for: the probe's CI matrix, the panel's image legs, and the published sets."""
    import ci_changes
    targets = set(ci_changes.PROBE_TARGETS)
    targets.update(leg["images"].split("-")[0] for leg in ci_changes.PANEL_LEGS)
    published = json.loads((ROOT / "plugin" / "targets.json").read_text())["targets"]
    targets.update(entry["chip"] for entry in published.values() if entry.get("chip"))
    return sorted(targets)


def catalogue_names():
    """The chip names the firmware's own catalogue and the board files spell."""
    table = re.search(r"bfp_chip_name\(bfp_chip_t chip\).*?\n\}", DERIVATION.read_text(), re.S)
    names = set(re.findall(r'"(ESP32[A-Z0-9-]*)"', table.group(0) if table else ""))
    for board in sorted((ROOT / "boards").glob("*.yml")):
        names.update(re.findall(r"^\s*chip:\s*(ESP32[A-Z0-9-]*)", board.read_text(), re.M))
    return names


def firmware_sources():
    """Every firmware source that may not spell a chip name, with its text."""
    for tree in NAME_FREE_TREES:
        for source in sorted((ROOT / tree).rglob("*.[ch]")):
            if "/test" in str(source) or source.name.startswith("test_"):
                continue
            if source.is_relative_to(DERIVATION.parent):   # board_fp itself: the one speller, as when it lay under probe/
                continue
            yield str(source.relative_to(ROOT)), source.read_text(errors="replace")


def other_spellers(sources):
    """A chip name written anywhere but the derivation, and the word `unknown` beside a chip key."""
    found = []
    for name, body in sources:
            for number, line in enumerate(body.splitlines(), 1):
                where, code = "%s:%d" % (name, number), line.strip()
                if code.startswith(("*", "/*", "//")):   # prose may name a chip; only code may not spell one
                    continue
                if re.search(r'"ESP32[^"]*"', code):
                    found.append("%s: a chip name spelled outside the derivation: %s" % (where, code[:80]))
                if re.search(r'\\"chip\\"', code) and "unknown" in code:
                    found.append("%s: `unknown` offered as a chip: %s" % (where, code[:80]))
    return found


def problems_found(names, targets, catalogue, families, derivation, sources):
    """Every way the chip a firmware names can stop matching the page, the catalogue or its own derivation."""
    problems = []
    for target in targets:
        if target not in names:
            problems.append("%s is built but the derivation's table does not say what it is called" % target)
    for target, name in sorted(names.items()):
        family = families.get(target)
        if family and family != name:
            problems.append("%s derives to %s and the flashing page calls it %s" % (target, name, family))
        if name not in catalogue:
            problems.append("%s derives to %s, which neither board_fp nor a board file spells" % (target, name))
    for target, family in sorted(families.items()):
        if names.get(target, family) != family:
            problems.append("the page's %s is %s and the table says %s" % (target, family, names[target]))
    if "CHIP_ESP32" in derivation:
        problems.append("%s: the derivation reads chip models again, which is the table that went stale"
                        % DERIVATION.relative_to(ROOT))
    return problems + other_spellers(sources)


def check():
    import boardsite
    names, problems = expected_names()
    targets = built_targets()
    problems += problems_found(names, targets, catalogue_names(), boardsite.CHIP_FAMILY,
                               DERIVATION.read_text(), firmware_sources())
    for problem in problems:
        print("  " + problem)
    print("chipname: %s, %d targets built, %d named"
          % ("%d problem(s)" % len(problems) if problems else "ok", len(targets), len(names)))
    return 1 if problems else 0


# Each way this check fails, planted: a target nobody named, a spelling the page does not use, the chip-model table back,
# and a firmware that spells a name of its own. A check whose failure nobody has seen is not a check.
PLANTED = (
    ("a built target with no name", dict(names={"esp32": "ESP32"}, targets=["esp32", "esp32p4"])),
    ("a spelling the page does not use", dict(names={"esp32p4": "ESP32P4"}, catalogue={"ESP32P4"})),
    ("a name the catalogue never spells", dict(names={"esp32p4": "ESP32-P4", "esp32x9": "ESP32-X9"})),
    ("the chip-model table back in the derivation", dict(derivation="case CHIP_ESP32: ...")),
    ("a firmware that spells a chip name", dict(sources=[("panel/main/panel_setup.c", '  const char *model = "ESP32-S3";')])),
    ("`unknown` offered as a chip", dict(sources=[("panel/main/panel_setup.c", '  emit("\\"chip\\":\\"%s\\"", "unknown");')])),
)


def selftest():
    sound = dict(names={"esp32p4": "ESP32-P4"}, targets=["esp32p4"], catalogue={"ESP32-P4"},
                 families={"esp32p4": "ESP32-P4"}, derivation="", sources=[])
    fails = 0
    if problems_found(**sound):
        print("  FAIL  a sound table reads as a problem: %s" % problems_found(**sound))
        fails += 1
    for what, planted in PLANTED:
        found = problems_found(**{**sound, **planted})
        print("  %-42s %s" % (what, found[0] if found else "NOT CAUGHT"))
        fails += not found
    print("chipname selftest: %s" % ("%d not caught" % fails if fails else "every planted fault caught"))
    return 1 if fails else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("check", "names", "selftest"))
    command = parser.parse_args().command
    if command == "selftest":
        return selftest()
    if command == "names":
        names, _ = expected_names()
        for target in built_targets():
            print("%-10s %s" % (target, names.get(target, "- no name, so no chip key")))
        return 0
    return check()


if __name__ == "__main__":
    sys.exit(main())
