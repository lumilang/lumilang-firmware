#!/usr/bin/env python3
"""
display_sources — every offered board's display and touch settings cite the vendor example they were read from.

@req HW-199

    python3 tools/display_sources.py check            # exit 1 on a gap the baseline does not list, or a listed gap now closed
    python3 tools/display_sources.py report [--list]  # gaps per field; --list names every board and its gaps
    python3 tools/display_sources.py record           # rewrite the baseline to today's gaps (name the cause in the PR)

A board is every hand-written boards/*.yml and every catalogue board the page offers (experimental_boards.plan). A field
is cited when the board file's `provenance:` names it (or its block: `panel.rotation`, `timing`) with a GitHub URL pinned
to a commit and a #L line, another https URL, or a harvested source key and its line. `entry` cites nothing. Absent and
cited reads as the source's default (off, rgb, no offset); absent and uncited is a gap, the CrowPanel rotary's fault.
"""
import argparse
import json
import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools" / "display_sources_baseline.json"
LOADER = getattr(yaml, "CSafeLoader", yaml.SafeLoader)
GITHUB = re.compile(r"^https://(?:github\.com|raw\.githubusercontent\.com)/")   # namecheck: ok GitHub is the host's own name
COMMIT = re.compile(r"/[0-9a-f]{40}/")
NOT_CITATIONS = ("manual", "licence", "matched_on")


def tft(board):
    return (board.get("panel") or {}).get("tech") != "epaper"


def bus_of(board):
    panel = board.get("panel") or {}
    return panel.get("bus") or panel.get("interface")


def has_touch(board):
    return bool(board.get("touch"))


def touch_on_i2c(board):
    """A touch not on SPI; a resistive SPI one is calibrated by taps, so its axes and reset cite nothing."""
    return has_touch(board) and board["touch"].get("bus") != "spi"


# The fields the check names, the board files' paths that state them, and the boards they apply to.
FIELDS = {
    "panel.invert": (("panel.invert",), lambda board: True),
    "panel.rgb_order": (("panel.rgb_order",), tft),
    "panel.swap_xy": (("panel.swap_xy", "panel.rotation.swap_xy", "panel.rotation"), lambda board: True),
    "panel.mirror_x": (("panel.mirror_x", "panel.rotation.mirror_x", "panel.rotation"), lambda board: True),
    "panel.mirror_y": (("panel.mirror_y", "panel.rotation.mirror_y", "panel.rotation"), lambda board: True),
    "panel.offset": (("panel.offset",), lambda board: tft(board) and bus_of(board) in ("spi", "qspi", "i80")),
    "panel.backlight": (("pins.backlight", "panel.pins.backlight"), tft),
    "panel.backlight_active": (("backlight_active", "panel.pins.backlight_active"), tft),
    "panel.rst": (("pins.rst", "panel.pins.rst"), lambda board: True),
    "panel.timing": (("timing", "panel.timing", "mipi_dsi", "panel.dsi"), lambda board: bus_of(board) in ("rgb", "mipi_dsi")),
    "panel.bits_per_pixel": (("panel.bits_per_pixel",), lambda board: bus_of(board) == "mipi_dsi"),
    "touch.controller": (("touch.controller",), has_touch),
    "touch.addr": (("touch.addr",), touch_on_i2c),
    "touch.flipped": (("touch.flipped",), touch_on_i2c),
    "touch.rst": (("touch.rst", "touch.pins.rst"), touch_on_i2c),
}


def citation(where, line=None):
    """True when `where` (a URL, or a harvested `source:file`) and `line` name a place a reader can open."""
    text = str(where)
    if text.startswith("https://"):
        return not GITHUB.match(text) or bool(COMMIT.search(text)) and ("#L" in text or isinstance(line, int))
    return ":" in text and isinstance(line, int)


def cited_paths(board):
    """Every path the board's `provenance:` cites."""
    cited = set()
    for key, facts in (board.get("provenance") or {}).items():
        if isinstance(facts, str):   # a hand-written board's flat map: path -> URL
            cited |= {key} if citation(facts) else set()
            continue
        for path, where in (facts or {}).items():
            if path in NOT_CITATIONS:
                continue
            ok = citation(where) if key == "manual" else citation(key.removeprefix("vendor:"), where)
            cited |= {path} if ok else set()
    return cited


def leaves(value, path):
    """The dotted paths of every scalar under `value`, which sits at `path`."""
    if isinstance(value, dict):
        return {leaf for key, inner in value.items() for leaf in leaves(inner, f"{path}.{key}")}
    return {path}


def covered(board, cited, stated):
    """The block at `stated` is cited whole, or each value it holds is."""
    if stated in cited:
        return True
    value = board
    for key in stated.split("."):
        value = value.get(key) if isinstance(value, dict) else None
    return isinstance(value, dict) and bool(value) and leaves(value, stated) <= cited


def gaps(board):
    """The named fields that apply to the board and that its provenance does not cite."""
    cited = cited_paths(board)
    return [field for field, (paths, applies) in FIELDS.items() if applies(board) and not any(covered(board, cited, stated) for stated in paths)]


def boards(root=ROOT):
    """{id: board} of every board the check covers: the hand-written files, then the offered catalogue entries."""
    out = {path.stem: yaml.load(path.read_text(), Loader=LOADER) for path in sorted((root / "boards").glob("*.yml"))}
    sys.path.insert(0, str(root / "tools"))
    import experimental_boards
    offered, _ = experimental_boards.plan(root=root)
    entries = {str(entry["id"]): entry for entry in experimental_boards.catalogue_document(root)["boards"]}
    for record in offered.values():
        out.setdefault(record["catalogue_id"], entries[record["catalogue_id"]])
    return out


def all_gaps(root=ROOT):
    return {ident: missing for ident, board in boards(root).items() if (missing := gaps(board))}


def problems(found=None, baseline=None):
    """Lines naming each gap the baseline lacks and each listed gap now closed; empty when the tree holds the ratchet."""
    found = all_gaps() if found is None else found
    baseline = json.loads(BASELINE.read_text()) if baseline is None else baseline
    out = []
    for ident in sorted(set(found) | set(baseline)):
        new, closed = set(found.get(ident, [])) - set(baseline.get(ident, [])), set(baseline.get(ident, [])) - set(found.get(ident, []))
        out += [f"{ident}: {field} has no cited source (provenance: {field}: <pinned URL>#L<line>)" for field in sorted(new)]
        out += [f"{ident}: {field} is cited or no longer applies; drop it from {BASELINE.name} (record)" for field in sorted(closed)]
    return out


def report(listing):
    checked = boards()
    found = {ident: missing for ident, board in checked.items() if (missing := gaps(board))}
    print(f"{len(checked)} boards, {len(found)} with a gap, {sum(map(len, found.values()))} gaps")
    for field in FIELDS:
        print(f"  {field}: {sum(field in missing for missing in found.values())}")
    for ident, missing in sorted(found.items()) if listing else ():
        print(f"{ident}: {', '.join(missing)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("@req")[0].strip(), formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("command", choices=("check", "report", "record"))
    parser.add_argument("--list", action="store_true", help="report: every board and its gaps")
    args = parser.parse_args()
    if args.command == "record":
        BASELINE.write_text(json.dumps(all_gaps(), indent=1, sort_keys=True) + "\n")
    elif args.command == "report":
        report(args.list)
    else:
        found = problems()
        print("\n".join(found) or "display sources ok")
        return 1 if found else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
