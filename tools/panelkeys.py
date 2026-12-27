#!/usr/bin/env python3
"""panelkeys - a `panel:` key in a board file that no reader reads is a typo left at its default, so the board check
refuses it with its file and line (display-fleet#2933). Kept out of boardgen.py: the image build reads boardgen, and
these readers' sources are this check's input, not the firmware's. Run by tools/test_boards.py (CI's board data).
@req HW-1
"""
from pathlib import Path

import yaml

from boardgen import ROOT, is_inert

# The known keys are the words the readers look a key up with, read from their source; PANEL_RECORDED holds the rest.

PANEL_READERS = ("tools/boardgen.py", "tools/boardnvs.py", "tools/mksite.py", "tools/boardsite.py", "tools/boardview.py",
                 "tools/harvest_boards/display_facts.py")
PANEL_TEST_READERS = ("tools/test_boards.py", "components/board_io/test/test_board_io.py")   # their `.get("k")` only
# Under `panel:`, by dotted path. A key that a reader comes to read is dropped here; a new one says why nothing reads it.
PANEL_RECORDED = {
    "note": "free text for a person: what no field holds yet (display-fleet#2921)",
    "readback": "whether this wiring can read the controller's ID back (an RD or MISO line); evidence, not configuration",
    "model": "the e-paper glass's part number; the controller selects the driver",
    "refresh": "the e-paper driver's full and partial refresh as board_io's driver does it, recorded beside the glass",
    "needs_gap": "the glass needs an offset nobody has measured yet; the measured one is panel.offset",
    "bits_per_pixel": "the colour depth the vendor's code runs; board_io drives the panel at 16",
    "framebuffers": "how many framebuffers the DSI panel scans; board_io_dsi.c takes two",
    "init_override": "HW-69: board_io_init.c's table transcribes it by board id; nothing reads it from the file",
    "timing.freq_write_hz": "the vendor's bus clock; the panel runs its own",
    "timing.dlen_16bit": "a 16-bit i80 data bus, as the vendor's code sets it; panel.pins.data gives the width",
    "timing.bus_shared": "the vendor's code shares the bus with another device; recorded",
    "dsi.virtual_channel": "the DSI link's virtual channel as the vendor's code sets it; board_io uses 0",
    "dsi.dbi_cmd_bits": "the DBI command width as the vendor's code sets it; board_io uses 8",
    "dsi.dbi_param_bits": "the DBI parameter width as the vendor's code sets it; board_io uses 8",
}


def looked_up(tree, gets_only=False):
    """The strings a Python module looks a key up with: `.get("k")`, a read `x["k"]`, `"k" in x`, and the members of a
    tuple, list or set (the names a reader loops over, BUS_PINS); with gets_only, `.get("k")` alone."""
    import ast
    found = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == "get" and node.args:
            keys = node.args[:1]
        elif gets_only:
            continue
        elif isinstance(node, ast.Subscript) and isinstance(node.ctx, ast.Load):
            keys = [node.slice]
        elif isinstance(node, ast.Compare) and isinstance(node.ops[0], (ast.In, ast.NotIn)):
            keys = [node.left]
        elif isinstance(node, (ast.Tuple, ast.List, ast.Set)):
            keys = node.elts
        else:
            continue
        found |= {key.value for key in keys if isinstance(key, ast.Constant) and isinstance(key.value, str)}
    return found


def panel_reads():
    """Every word PANEL_READERS look a key up with, and PANEL_TEST_READERS' `.get("k")`."""
    import ast
    return set().union(*(looked_up(ast.parse((ROOT / name).read_text()), name in PANEL_TEST_READERS)
                         for name in PANEL_READERS + PANEL_TEST_READERS))


def panel_nodes(node, prefix="panel"):
    """(dotted key, key node) of each key under a composed mapping, not descending into a PANEL_RECORDED key."""
    for key, value in node.value if isinstance(node, yaml.MappingNode) else []:
        dotted = f"{prefix}.{key.value}"
        yield dotted, key
        if dotted.removeprefix("panel.") not in PANEL_RECORDED:
            yield from panel_nodes(value, dotted)


def panel_keys_of(text):
    """{dotted key: line} of everything under a board file's `panel:`, from its YAML text; {} for an inert file."""
    document = yaml.compose(text)
    if is_inert(yaml.safe_load(text)) or not isinstance(document, yaml.MappingNode):
        return {}
    panel = next((value for key, value in document.value if key.value == "panel"), None)
    return {dotted: key.start_mark.line + 1 for dotted, key in panel_nodes(panel)}


def panel_key_meant(dotted, known, reads):
    """The known key a refused one is probably meant to be, or None: the closest key the same map holds in a board file (the
    known keys given), else the closest word a reader reads."""
    import difflib
    parent, name = dotted.rsplit(".", 1)
    beside = sorted({other.rsplit(".", 1)[1] for other in known if other.rsplit(".", 1)[0] == parent})
    meant = difflib.get_close_matches(name, beside, 1, 0.7) or difflib.get_close_matches(name, sorted(reads), 1, 0.8)
    return meant[0] if meant else None


def panel_key_refusals(paths):
    """@req HW-1: one line per key under `panel:` that no reader reads and PANEL_RECORDED does not hold, as `file:line`, with
    the known key it is probably meant to be, among those these files and boards/*.yml state."""
    reads = panel_reads()
    stated = {Path(path): panel_keys_of(Path(path).read_text()) for path in paths}
    pool = {dotted for path in [*stated, *(ROOT / "boards").glob("*.yml")] for dotted in stated.get(path) or panel_keys_of(path.read_text())}
    known = {dotted for dotted in pool if dotted.rsplit(".", 1)[1] in reads or dotted.removeprefix("panel.") in PANEL_RECORDED}
    refusals = []
    for path, keys in stated.items():
        where = path.resolve().relative_to(ROOT) if path.resolve().is_relative_to(ROOT) else path
        for dotted, line in ((dotted, line) for dotted, line in keys.items() if dotted not in known):
            meant = panel_key_meant(dotted, known, reads)
            refusals.append(f"{where}:{line}: {dotted} is a key no board reader reads, so it would be ignored and what it sets "
                            f"keeps its default (display-fleet#2933). Fix: "
                            + (f"spell it `{meant}` if that is what it means; " if meant else "")
                            + "prose goes under panel.note, and a fact nothing reads into boardgen.PANEL_RECORDED with why")
    return refusals


def refuse_panel_keys(directory=ROOT / "boards"):
    """Exit on any panel_key_refusals() of the board files, naming every one at once. @req HW-1"""
    refusals = panel_key_refusals(sorted(Path(directory).glob("*.yml")))
    if refusals:
        raise SystemExit("\n".join(refusals))
