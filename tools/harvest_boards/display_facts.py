"""Display size, shape and technology for the corpus entries whose names, controller or active area state them. @req HW-109

A filled fact is `panel.diagonal_inch`, `panel.shape` or `panel.tech`, and the key beside it, `<fact>_source`, says how it
was reached: `declared` (a board file's own statement), `name` (the product name or model number), `spec` (the controller
family's datasheet class) or `computed` (arithmetic on the active area or the resolution) or, for a diagonal only a name states, `estimated` (a marketed figure, not a measurement); a round panel's diagonal is its diameter. A fact no rule reaches stays
absent: unknown is not a value. A name rule is vendor-specific on purpose; two vendors read the same digits differently.
"""
import math
import re

SHAPES = ("rect", "round", "other")
TECHNOLOGIES = ("tft", "oled", "epaper", "other")
SOURCES = ("declared", "name", "spec", "computed", "estimated")
DERIVED = SOURCES[1:]
FIELDS = ("diagonal_inch", "diagonal_marketed", "shape", "tech")
DIAGONAL_RANGE = (0.3, 30.0)
DENSITY_RANGE = (60, 700)   # pixels per inch along the diagonal, as tools/test_boards.py bounds a board file
DENSITY_UNUSUAL = 250   # above this a diagonal needs a diagonal_note; a small AMOLED can be this sharp
STATED_DENSITY = re.compile(r"\b(\d+) dpi\b")
TOLERANCE = 0.05
SNAP = 0.03   # a recorded diagonal this close to a marketed size also carries that size
MARKETED = (0.96, 1.14, 1.28, 1.3, 1.47, 1.54, 1.69, 1.8, 1.9, 2.0, 2.2, 2.4, 2.8, 3.2, 3.5, 4.0, 4.3, 5.0, 5.5, 5.7, 7.0, 7.5, 8.0, 9.0, 10.1, 10.85, 13.3)

# Controller family -> (technology, the largest panel in pixels it can address, or None).
CONTROLLERS = {name: ("tft", limit) for name, limit in (
    ("ST7789", (240, 320)), ("ST7735", (132, 162)), ("ILI9341", (240, 320)), ("ILI9342", (240, 320)),
    ("ILI9481", (320, 480)), ("ILI9486", (320, 480)), ("ILI9488", (320, 480)), ("ST7796", (320, 480)),
    ("HX8357", (320, 480)), ("GC9A01", (240, 240)), ("GC9107", (128, 160)), ("ST7701", None), ("ST7262", None),
    ("ST77916", None), ("NV3041A", None), ("GC9503", None), ("JD9165", None), ("JD9365", None), ("ILI9881C", None),
    ("EK79007", None), ("ST7123", None), ("HI8561", None), ("RM68120", None), ("RM68140", None), ("SSD1963", None),
    ("SPD2010", None), ("AXS15231B", None))}
CONTROLLERS.update({name: ("oled", limit) for name, limit in (
    ("SSD1306", (128, 64)), ("SSD1351", (128, 128)), ("SH1107", (128, 128)), ("RM67162", None), ("RM690B0", None),
    ("RM69A10", None), ("SH8601", None), ("CO5300", None))})
CONTROLLERS.update({name: ("epaper", None) for name in ("EPD", "GDEW", "IL3820", "IT8951", "UC8179", "SSD1683")})
NAME_TECHNOLOGY = (("oled", re.compile(r"\b(?:am)?oled\b", re.I)), ("epaper", re.compile(r"\be-?(?:ink|paper)\b", re.I)))
NAME_SHAPE = (("round", re.compile(r"\bround\b(?!\s*rect)", re.I)), ("rect", re.compile(r"\bsquare\b", re.I)))
EXPLICIT = re.compile(r"(?<![\d.])(\d{1,2}(?:\.\d{1,2})?)\s?(?:inch|in\b|\"|″)", re.I)
WAVESHARE = re.compile(r"(?:LCD|AMOLED)-(\d{1,2}(?:\.\d{1,2})?)[A-Za-z]*(?:-[A-Za-z]+)?$")
UNDERSCORED = re.compile(r"(?:lcd|amoled|tft|touch)_(\d{1,2})_(\d{1,2})(?:_prism|_long)?$")
SUNTON = re.compile(r"(?<!\d)(\d{2})(\d{2})s(\d{3})(?!\d)", re.I)
BRIDGES = ("LT8912B",)   # an HDMI bridge: whatever monitor is plugged in, no panel of its own
SUNTON_EXCEPTION = "012"   # 2424S012 is a 1.28 inch round panel, not 1.2
VENDORS = {"sunton": ("sunton",), "underscored": ("waveshare", "lilygo", "makerfabs"), "waveshare": ("waveshare",)}


def names_of(entry):
    return [str(name) for name in [entry.get("board"), *(entry.get("aliases") or [])] if name]


def words_of(entry):
    return " ".join([str(entry["id"]), *names_of(entry)]).replace("_", " ")


def vendor_is(entry, key):
    """The entry's vendor, or failing that its id's first word, is one of the vendors that rule is valid for."""
    claimed = str(entry.get("vendor") or "").lower()
    return any(claimed.startswith(vendor) or str(entry["id"]).startswith(vendor) for vendor in VENDORS[key])


def sunton_candidates(entry, resolution):
    """Sunton's ESP32-WWHHSddd: the module's pixels in tens, then the diagonal in tenths of an inch; checked against the pixels."""
    found = vendor_is(entry, "sunton") and SUNTON.search(" ".join([str(entry["id"]), *names_of(entry)]))
    if not found or found.group(3) == SUNTON_EXCEPTION:
        return []
    prefix = sorted((int(found.group(1)) * 10, int(found.group(2)) * 10))
    if resolution and any(not agrees(model, pixels) for model, pixels in zip(prefix, sorted(resolution))):
        return []
    return [int(found.group(3)) / 10]


def named_candidates(entry):
    """Every size the entry's own names state: an explicit `N inch`, Waveshare's `LCD-N`, an underscored id of three vendors."""
    out = [float(size) for name in names_of(entry) for size in EXPLICIT.findall(name)]
    if vendor_is(entry, "waveshare"):
        out += [float(found.group(1)) for name in names_of(entry) if (found := WAVESHARE.search(name))]
    if vendor_is(entry, "underscored") and (found := UNDERSCORED.search(str(entry["id"]))):
        out.append(float(f"{found.group(1)}.{found.group(2)}"))
    return out


def resolution_of(panel):
    width, height = panel.get("width"), panel.get("height")
    return (width, height) if type(width) is int and type(height) is int else None


def density_of(inches, resolution, round_shape):
    """Pixels per inch; a round panel's size is its diameter, so its pixels are counted across the diameter."""
    return (max(resolution) if round_shape else math.hypot(*resolution)) / inches


def density_fits(inches, resolution, round_shape=False):
    return not resolution or DENSITY_RANGE[0] <= density_of(inches, resolution, round_shape) <= DENSITY_RANGE[1]


def agrees(left, right):
    return abs(left - right) <= TOLERANCE * max(left, right)


def area_diagonals(panel, shape):
    """The sizes the active area can mean: a round panel's size is its diameter, a square area of unknown shape may be either."""
    width, height = panel.get("width_mm"), panel.get("height_mm")
    if not all(isinstance(side, (int, float)) for side in (width, height)):
        return None
    if shape == "round":
        return [round(max(width, height) / 25.4, 2)]
    hypotenuse = round(math.hypot(width, height) / 25.4, 2)
    return [hypotenuse, round(width / 25.4, 2)] if shape is None and agrees(width, height) else [hypotenuse]


def diagonal_candidate(entry):
    """(inches, source) or None before the plausibility gate: the one size every name and number agrees on, else the area's."""
    panel = entry.get("panel") or {}
    found = named_candidates(entry) + sunton_candidates(entry, resolution_of(panel))
    named = round(found[0], 2) if found and agrees(min(found), max(found)) else None
    shape = shape_of(entry)
    areas = area_diagonals(panel, shape and shape[0])
    if areas is None:
        return (named, "estimated") if named else None
    if len(areas) == 1:
        return areas[0], "computed"
    return (named, "estimated") if named and any(agrees(named, area) for area in areas) else None


def plausible(inches, panel, round_shape=False):
    return DIAGONAL_RANGE[0] <= inches <= DIAGONAL_RANGE[1] and density_fits(inches, resolution_of(panel), round_shape)


def diagonal_of(entry):
    """(inches, source) or None: the candidate, dropped when its size and the pixels give an impossible density."""
    candidate = diagonal_candidate(entry)
    shape = shape_of(entry)
    return candidate if candidate and plausible(candidate[0], entry.get("panel") or {}, bool(shape and shape[0] == "round")) else None


def marketed_of(inches):
    """The nearest marketed size when the diagonal is within SNAP of it, else None."""
    nearest = min(MARKETED, key=lambda size: abs(size - inches))
    return nearest if abs(nearest - inches) <= SNAP * nearest else None


def diagonal_flag(inches, panel):
    """Why a diagonal needs a `diagonal_note`, or None: over DENSITY_UNUSUAL dpi, or no marketed size within TOLERANCE of it."""
    resolution = resolution_of(panel)
    if resolution and density_of(inches, resolution, panel.get("shape") == "round") > DENSITY_UNUSUAL:
        return f"{inches} inch over {resolution[0]}x{resolution[1]} is above {DENSITY_UNUSUAL} dpi"
    if all(abs(size - inches) > TOLERANCE * size for size in MARKETED):
        return f"{inches} inch is near no marketed size"
    return None


def diagonal_problems(inches, panel, note):
    """An unusual diagonal needs a note, a sharp square grid must say whether it is round, and a density the note states
    must be the panel's own. @req HW-109"""
    if isinstance(inches, bool) or not isinstance(inches, (int, float)) or inches <= 0:
        return []
    note = note.strip() if isinstance(note, str) else ""
    flag = diagonal_flag(inches, panel)
    out = [f"{flag}: correct the diagonal, or state `diagonal_note` (the reason and a reference)"] if flag and not note else []
    resolution = resolution_of(panel)
    if not resolution:
        return out
    density = density_of(inches, resolution, panel.get("shape") == "round")
    size = f"{inches} inch over {resolution[0]}x{resolution[1]}"
    if density > DENSITY_UNUSUAL and resolution[0] == resolution[1] and panel.get("shape") is None:
        out.append(f"{size} is {density:.0f} dpi if square and {density_of(inches, resolution, True):.0f} if round: state `shape`")
    return out + [f"diagonal_note states {stated} dpi and {size} is {density:.0f}"
                  for stated in STATED_DENSITY.findall(note) if abs(int(stated) - density) > 1]


def controllers_of(panel):
    value = panel.get("controller")
    return [str(member).strip() for member in (value if isinstance(value, list) else [value]) if member]


def controller_technology(panel):
    """The technology every named controller agrees on, when each fits the panel's pixels; else None."""
    resolution = resolution_of(panel)
    found = set()
    for member in controllers_of(panel):
        known = next((CONTROLLERS[family] for family in CONTROLLERS if member.upper().startswith(family)), None)
        if not known or (known[1] and resolution and any(pixels > most for pixels, most in zip(sorted(resolution), sorted(known[1])))):
            return None
        found.add(known[0])
    return found.pop() if len(found) == 1 else None


def technology_of(entry):
    named = {technology for technology, pattern in NAME_TECHNOLOGY if pattern.search(words_of(entry))}
    from_controller = controller_technology(entry.get("panel") or {})
    if len(named) > 1 or (named and from_controller and named != {from_controller}):
        return None
    return (named.pop(), "name") if named else ((from_controller, "spec") if from_controller else None)


def shape_of(entry):
    """(shape, source) or None: what the entry declares, else what its name, controller or grid settles."""
    panel = entry.get("panel") or {}
    if panel.get("shape") and panel.get("shape_source") == "declared":
        return panel["shape"], "declared"
    resolution = resolution_of(panel)
    named = {shape for shape, pattern in NAME_SHAPE if pattern.search(words_of(entry))}
    if len(named) == 1:
        shape = named.pop()
        return None if shape == "round" and resolution and resolution[0] != resolution[1] else (shape, "name")
    if controllers_of(panel) == ["GC9A01"] and resolution == (240, 240):
        return "round", "spec"
    if resolution and abs(resolution[0] - resolution[1]) > TOLERANCE * max(resolution):
        return "rect", "computed"
    return None


def facts_of(entry):
    """{field: (value, source)} for the facts the entry's panel, names and controller settle."""
    if any(member.upper().startswith(BRIDGES) for member in controllers_of(entry.get("panel") or {})):
        return {}
    found = {"diagonal_inch": diagonal_of(entry), "shape": shape_of(entry), "tech": technology_of(entry)}
    return {field: pair for field, pair in found.items() if pair}


def source_key(field):
    return f"{field}_source"


def unfill(entry):
    """The entry without the facts a previous build derived; a `declared` fact stays."""
    panel = entry.get("panel")
    if isinstance(panel, dict):
        for field in FIELDS:
            if panel.get(source_key(field)) in DERIVED:
                del panel[field], panel[source_key(field)]
    return entry


def fill(entry):
    """The entry with the facts its rules reach, beside where each came from; a fact the entry already states stays."""
    panel = entry.get("panel")
    if not isinstance(panel, dict):
        return entry
    for field, (value, source) in facts_of(entry).items():
        if panel.get(field) is None:
            panel[field], panel[source_key(field)] = value, source
    snapped = marketed_of(panel["diagonal_inch"]) if panel.get("diagonal_inch") is not None else None
    if snapped and panel.get("diagonal_marketed") is None:
        panel["diagonal_marketed"], panel[source_key("diagonal_marketed")] = snapped, "computed"
    return entry


def vocabulary_problems(facts, panel, who):
    diagonal, resolution = facts["diagonal_inch"][0], resolution_of(panel)
    out = []
    if diagonal is not None and (isinstance(diagonal, bool) or not isinstance(diagonal, (int, float))
                                 or not DIAGONAL_RANGE[0] <= diagonal <= DIAGONAL_RANGE[1]):
        out.append(f"{who}: diagonal_inch {diagonal!r} is not a number from {DIAGONAL_RANGE[0]} to {DIAGONAL_RANGE[1]}")
    elif diagonal is not None and not density_fits(diagonal, resolution, panel.get("shape") == "round"):
        out.append(f"{who}: {diagonal} inch over {resolution} pixels is outside {DENSITY_RANGE[0]}-{DENSITY_RANGE[1]} dpi")
    return out + [f"{who}: {field} {facts[field][0]!r} is not one of {', '.join(words)}"
                  for field, words in (("shape", SHAPES), ("tech", TECHNOLOGIES))
                  if facts[field][0] is not None and facts[field][0] not in words]


def source_problems(facts, who):
    out = [f"{who}: {field} has {source!r} for {source_key(field)}, not one of {', '.join(SOURCES)}"
           for field, (value, source) in facts.items() if value is not None and source not in SOURCES]
    return out + [f"{who}: {source_key(field)} without {field}" for field, (value, source) in facts.items()
                  if value is None and source is not None]


def problems(panel, diagonal_inch=None, diagonal_inch_source=None, who="panel", diagonal_note=None):
    """What is wrong with the facts in one panel block; a board file keeps its diagonal beside the block, so it is passed in."""
    facts = {"diagonal_inch": (panel.get("diagonal_inch", diagonal_inch), panel.get("diagonal_inch_source", diagonal_inch_source)),
             "shape": (panel.get("shape"), panel.get("shape_source")), "tech": (panel.get("tech"), panel.get("tech_source"))}
    resolution = resolution_of(panel)
    out = vocabulary_problems(facts, panel, who) + source_problems(facts, who)
    if facts["shape"][0] == "round" and resolution and resolution[0] != resolution[1]:
        out.append(f"{who}: shape round with a {resolution} pixel grid")
    inches, note = facts["diagonal_inch"][0], panel.get("diagonal_note", diagonal_note)
    out += [f"{who}: {problem}" for problem in diagonal_problems(inches, panel, note)]
    if panel.get("diagonal_marketed") not in (None, *MARKETED):
        out.append(f"{who}: diagonal_marketed {panel['diagonal_marketed']!r} is not a marketed size")
    if facts["diagonal_inch"][1] == "computed" and not (panel.get("width_mm") and panel.get("height_mm")):
        out.append(f"{who}: diagonal_inch is computed and the panel states no active area")
    return out
