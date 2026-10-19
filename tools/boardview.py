#!/usr/bin/env python3
"""
boardview: the board files and the reference corpus merged into one bundle, boards/board-data.json.

@req HW-145

    python3 tools/boardview.py              write the bundle
    python3 tools/boardview.py --check      exit 1 when the committed bundle differs from its sources (CI)
    python3 tools/boardview.py --show ID    one board's record, by id or alias

Layout and rules: boards/README.md, "The board data bundle".
"""
import argparse
import json
import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
FORMAT, VERSION = "board-data", 1
LOADER = getattr(yaml, "CSafeLoader", yaml.SafeLoader)

# Each declared scan-relevant fact and what a source that says "none" turns into (None: it cannot be none).
FACTS = {
    "chip": "none", "flash_mb": 0, "psram_mb": 0,
    "display_bus": "none", "display_controller": "none", "display_width": 0, "display_height": 0, "display_pins": {},
    "touch_part": "none", "touch_addr": [], "touch_pins": {},
    "i2c_buses": [], "expanders": [], "battery": {}, "aux_pins": {},
    "i2c_complete": None,
}
STATES = ("value", "none", "unknown")
UNKNOWN = {"state": "unknown", "value": None}

CHIP = re.compile(r"ESP32(-[A-Z0-9]+)?")
ADDRESS = re.compile(r"(?:0x)?([0-9a-fA-F]{1,2})")
IDENTIFIER = re.compile(r"[A-Za-z0-9._-]+")
LEGEND = re.compile(r"^#\s+\[(\w)\]\s+(.+)$")
TAG = re.compile(r"\[(\w)\]")
DISPLAY_PIN_ROLES = ("sck", "mosi", "miso", "cs", "dc", "rst", "backlight", "wr", "rd", "pclk", "de", "hsync", "vsync",
                     "disp_enable", "te", "busy", "io0", "io1", "io2", "io3")
TOUCH_PIN_ROLES = ("sda", "scl", "int", "irq", "rst", "cs", "sck", "mosi", "miso")
BATTERY_PINS = ("adc", "adc_enable", "enable", "charge_status")
BATTERY_VALUES = ("divider", "capacity_mah")
# fact, block, key: where each layer states a scalar fact (a block of None is the top of the document)
CURATED_SCALARS = (("chip", "mcu", "chip"), ("flash_mb", "mcu", "flash_mb"), ("display_bus", "panel", "interface"),
                   ("display_controller", "panel", "controller"), ("display_width", "panel", "width"), ("display_height", "panel", "height"))
REFERENCE_SCALARS = (("chip", None, "mcu"), ("flash_mb", "module", "flash_mb"), ("psram_mb", "module", "psram_mb"),
                     ("display_bus", "panel", "bus"), ("display_width", "panel", "width"), ("display_height", "panel", "height"))
# What a `none:` key, in a board file's `touch: none` or a reference entry's `none: {touch: ...}`, says is absent.
NONE_FACTS = {"touch": ("touch_part", "touch_addr", "touch_pins"), "psram_mb": ("psram_mb",)}


def normal(identifier):
    """The spelling-blind form of an id: lower case, '-' and '.' as '_'."""
    return re.sub(r"[-.]", "_", str(identifier).split(":", 1)[-1].lower())


def is_number(raw):
    return isinstance(raw, int) and not isinstance(raw, bool)


def pin_of(raw):
    """A GPIO number, "none" for a pin a source says is not connected, else None (unknown)."""
    if raw == "none" or raw == -1:
        return "none"
    return raw if is_number(raw) and 0 <= raw <= 63 else None


def pins_of(mapping, roles):
    found = {role: pin_of(mapping.get(role)) for role in roles} if isinstance(mapping, dict) else {}
    return {role: pin for role, pin in found.items() if pin is not None}


def gpio_numbers(pins):
    return sorted({pin for pin in pins if is_number(pin)})


def address_of(raw):
    """Every address a source states, as lower case "0x5d" strings."""
    found = []
    for each in raw if isinstance(raw, list) else [raw]:
        matched = ADDRESS.fullmatch(format(each, "02x") if is_number(each) else str(each).strip())
        found += ["0x" + matched[1].lower().rjust(2, "0")] if matched else []
    return sorted(set(found))


def runs(numbers):
    """Sorted line numbers as "3-5,9"."""
    out = []
    for number in sorted(set(numbers)):
        if out and number == out[-1][1] + 1:
            out[-1][1] = number
        else:
            out.append([number, number])
    return ",".join(str(start) if start == end else f"{start}-{end}" for start, end in out)


def block_of(document, key):
    return document[key] if isinstance(document.get(key), dict) else {}


def usable(name, raw):
    if name == "chip":
        return isinstance(raw, str) and bool(CHIP.fullmatch(raw))
    if name == "psram_mb":
        return is_number(raw) and raw > 0
    return is_number(raw) if name == "flash_mb" else raw not in (None, "unknown")


def claim(value, paths, blocks=({},), none=False, flag="unverified"):
    """What a layer states: the value, where in the source, the blocks whose `unverified` flag judges it."""
    return {"value": value, "paths": paths, "blocks": blocks, "none": none, "flag": flag}


def stated(value, source, unverified, layer, none=False, manual=False):
    fact = {"state": "none" if none else "value", "value": value, "source": source, "unverified": unverified, "layer": layer}
    return {**fact, "manual": True} if manual else fact


def flagged(block, key="unverified"):
    """Unverified unless the block says `unverified: false`; absent is not a claim of verification."""
    return not (isinstance(block, dict) and block.get(key) is False)


def group_buses(rows):
    """Group (pair, part, addresses, role) rows into [{sda, scl, parts}], sorted and without duplicates."""
    buses = {}
    for pair, part, addresses, role in rows:
        known = buses.setdefault(pair, [])
        if not any(each["part"] == part and each["addr"] == addresses for each in known):
            known.append({"part": part, "addr": addresses, **({"role": role} if role else {})})
    return [{"sda": pair[0], "scl": pair[1], "parts": sorted(items, key=lambda each: (each["addr"], each["part"]))}
            for pair, items in sorted(buses.items())]


def pair_of(mapping):
    pair = (pin_of(mapping.get("sda")), pin_of(mapping.get("scl"))) if isinstance(mapping, dict) else (None, None)
    return pair if is_number(pair[0]) and is_number(pair[1]) else None


def part_of(entry):
    return str(entry.get("chip") or entry.get("part") or entry.get("controller") or entry.get("name") or "").strip()


# ---- the curated layer: a board file ----

def child(node, key):
    for key_node, value_node in node.value if isinstance(node, yaml.MappingNode) else []:
        if key_node.value == key:
            return value_node
    return None


def line_of(root, path):
    """The 1-based line a dotted path (`peripherals[3].addr`) starts on in a composed YAML tree, else None."""
    node = root
    for segment in path.split("."):
        key, _, index = segment.partition("[")
        node = child(node, key) if key else node
        node = item_at(node, int(index[:-1])) if index and node is not None else node
        if node is None:
            return None
    return node.start_mark.line + 1


def item_at(node, index):
    items = node.value if isinstance(node, yaml.SequenceNode) else []
    return items[index] if index < len(items) else None


class BoardFile:
    def __init__(self, path, relative):
        text = Path(path).read_text()
        self.relative = relative
        self.lines = text.splitlines()
        self.document = yaml.load(text, Loader=LOADER) or {}
        self.root = yaml.compose(text, Loader=LOADER)
        self.legend = self.read_legend()

    def read_legend(self):
        legend = {}
        for line in self.lines:
            if not line.startswith("#"):
                break
            matched = LEGEND.match(line)
            legend.update({matched[1]: matched[2]} if matched else {})
        return legend

    def tags_on(self, numbers):
        comments = (self.lines[number - 1].partition(" #")[2] for number in numbers)
        return sorted({tag for comment in comments for tag in TAG.findall(comment) if tag in self.legend})

    def cite(self, paths):
        """["boards/x.yml:12-14 [D] [B]"]: where the paths are, and the legend tags their comments carry."""
        numbers = [number for number in (line_of(self.root, path) for path in paths) if number]
        return [f"{self.relative}:{runs(numbers) or 1}" + "".join(f" [{tag}]" for tag in self.tags_on(numbers))]


def file_pairs(document):
    """name -> (sda, scl): the `buses:` entries with both pins, and the touch controller's own pair, named `touch`."""
    pairs = {name: pair_of(bus) for name, bus in (document.get("buses") or {}).items() if pair_of(bus)}
    touch_pair = pair_of(block_of(document, "touch").get("pins"))
    return {**pairs, **({"touch": touch_pair} if touch_pair else {})}


def file_parts(document):
    """[(path, entry, (sda, scl), role)] for every entry naming a known I2C bus and an address."""
    pairs, found, touch = file_pairs(document), [], block_of(document, "touch")
    if touch.get("bus") == "i2c" and "touch" in pairs and address_of(touch.get("addr")):
        found.append(("touch", touch, pairs["touch"], "touch"))
    for key in ("io_expander", "peripherals", "sensors"):
        entries = document.get(key)
        for index, entry in enumerate(entries if isinstance(entries, list) else [entries]):
            if isinstance(entry, dict) and entry.get("bus") in pairs and address_of(entry.get("addr")):
                found.append((f"{key}[{index}]" if isinstance(entries, list) else key, entry, pairs[entry["bus"]],
                              "expander" if key == "io_expander" else None))
    return found


def file_auxiliary_pins(document):
    buses = document.get("buses") or {}
    named = {name: pin_of(value) for name, value in buses.items()}
    card = buses.get("sd")
    found = {"button": [named.get(each.get("pin")) for each in document.get("keys") or [] if isinstance(each, dict)],
             "power_enable": [pin_of(each.get("gpio", each.get("pin"))) for each in document.get("power_enable") or [] if isinstance(each, dict)],
             "sd": [pin_of(value) for value in card.values()] if isinstance(card, dict) else []}
    return {role: gpio_numbers(pins) for role, pins in found.items() if gpio_numbers(pins)}


def psram_claim(mcu):
    raw = mcu.get("psram_mb")
    if raw != "none" and not is_number(raw):
        return {}
    flag = "psram_unverified" if "psram_unverified" in mcu else "unverified"
    return {"psram_mb": claim(0 if raw == "none" else raw, ["mcu.psram_mb"], [mcu], none=raw == "none", flag=flag)}


def touch_claims(document):
    touch = block_of(document, "touch")
    if document.get("touch") == "none":
        return {name: claim(FACTS[name], ["touch"], none=True) for name in NONE_FACTS["touch"]}
    claims = {}
    if isinstance(touch.get("controller"), str):
        claims["touch_part"] = claim(touch["controller"].strip(), ["touch.controller"], [touch])
    if address_of(touch.get("addr")):
        claims["touch_addr"] = claim(address_of(touch["addr"]), ["touch.addr"], [touch])
    if pins_of(touch.get("pins"), TOUCH_PIN_ROLES):
        claims["touch_pins"] = claim(pins_of(touch["pins"], TOUCH_PIN_ROLES), ["touch.pins"], [touch])
    return claims


def bus_claims(document):
    parts, claims = file_parts(document), {}
    complete = document.get("i2c_complete")
    if isinstance(complete, bool):
        claims["i2c_complete"] = claim(complete, ["i2c_complete"])
    if parts:
        rows = [(pair, part_of(entry), address_of(entry["addr"]), role) for _, entry, pair, role in parts]
        claims["i2c_buses"] = claim(group_buses(rows), [path for path, *_ in parts], [entry for _, entry, _, _ in parts])
    elif complete is True:
        claims["i2c_buses"] = claim(FACTS["i2c_buses"], ["i2c_complete"], none=True)
    expanders = [(path, entry) for path, entry, _, role in parts if role == "expander" or "expander" in str(entry.get("name", ""))]
    if expanders:
        value = [{"chip": part_of(entry), "addr": address_of(entry["addr"]), "bus": entry.get("bus")} for _, entry in expanders]
        claims["expanders"] = claim(value, [path for path, _ in expanders], [entry for _, entry in expanders])
    return claims


def battery_value(battery):
    return {**pins_of(battery, BATTERY_PINS), **{key: battery[key] for key in BATTERY_VALUES if key in battery}} if isinstance(battery, dict) else {}


def curated_claims(document):
    blocks = {key: block_of(document, key) for key in ("mcu", "panel")}
    claims = {name: claim(blocks[block][key], [f"{block}.{key}"], [blocks[block]])
              for name, block, key in CURATED_SCALARS if usable(name, blocks[block].get(key))}
    claims.update(psram_claim(blocks["mcu"]))
    claims.update(touch_claims(document))
    claims.update(bus_claims(document))
    if pins_of(blocks["panel"].get("pins"), DISPLAY_PIN_ROLES):
        claims["display_pins"] = claim(pins_of(blocks["panel"]["pins"], DISPLAY_PIN_ROLES), ["panel.pins"], [blocks["panel"]])
    if battery_value(document.get("battery")):
        claims["battery"] = claim(battery_value(document["battery"]), ["battery"], [document["battery"]])
    if file_auxiliary_pins(document):
        paths = [key for key in ("keys", "power_enable", "buses.sd") if key.split(".")[0] in document]
        claims["aux_pins"] = claim(file_auxiliary_pins(document), paths)
    return claims


def curated_facts(board):
    """Every fact a board file states; a fact it does not state is absent (unknown), never none."""
    return {name: stated(each["value"], board.cite(each["paths"]), any(flagged(block, each["flag"]) for block in each["blocks"]), "curated", none=each["none"])
            for name, each in curated_claims(board.document).items()}


# ---- the harvested layer: a reference entry ----

class ReferenceRow:
    def __init__(self, document, relative):
        self.document = document
        self.relative = relative
        self.index = {}
        for block, mapping in (document.get("provenance") or {}).items():
            for path, where in (mapping or {}).items():
                self.index.setdefault(path, []).append((block, where))

    def cite(self, prefixes):
        """The sources of every provenance path under the prefixes, one string per block ("esp_bsp:bsp/x.h:74-75"), and whether any is manual."""
        grouped = {}
        for path, entries in sorted(self.index.items()):
            if any(path == prefix or path.startswith((prefix + ".", prefix + "[")) for prefix in prefixes):
                for block, where in entries:
                    grouped.setdefault(block, []).append(where)
        sources = [self.describe(block, wheres) for block, wheres in sorted(grouped.items())]
        listed = self.document.get("source")
        return sources or [url for url in (listed if isinstance(listed, list) else []) if isinstance(url, str)] or [self.relative], "manual" in grouped

    @staticmethod
    def describe(block, wheres):
        numbers = [where for where in wheres if is_number(where)]
        texts = sorted({str(where) for where in wheres if not is_number(where)})
        return f"{block}:{runs(numbers)}" if numbers and not texts else f"{block}: " + "; ".join(texts + ([runs(numbers)] if numbers else []))


def reference_buses(document):
    rows, bare = [], set()
    for bus in document.get("i2c") or []:
        pair = pair_of(bus)
        devices = [(pair, str(each["chip"]).strip(), address_of(each.get("addr")), each.get("role")) for each in bus.get("devices") or [] if each.get("chip")]
        rows += devices if pair else []
        bare |= {pair} if pair and not devices else set()
    buses = group_buses(rows)
    known = {(each["sda"], each["scl"]) for each in buses}
    return sorted(buses + [{"sda": pair[0], "scl": pair[1], "parts": []} for pair in bare - known], key=lambda each: (each["sda"], each["scl"]))


def reference_auxiliary_pins(document):
    named = {role: [pin_of(each.get("pin")) for each in document.get(key) or [] if isinstance(each, dict) and "expander" not in each]
             for role, key in (("button", "buttons"), ("led", "leds"), ("power_enable", "power_enable"))}
    card = document.get("sd")
    named["sd"] = [pin_of(value) for field, value in card.items() if field != "detect"] if isinstance(card, dict) else []
    return {role: gpio_numbers(pins) for role, pins in named.items() if gpio_numbers(pins)}


def reference_touch_claims(touch):
    claims = {}
    if isinstance(touch.get("controller"), str):
        claims["touch_part"] = claim(touch["controller"].strip(), ["touch.controller"])
    if address_of(touch.get("addr")):
        claims["touch_addr"] = claim(address_of(touch["addr"]), ["touch.addr"])
    return claims


def reference_structured_claims(document, touch):
    touch_pins = pins_of(touch, TOUCH_PIN_ROLES)
    expanders = [{"chip": each.get("chip"), "addr": address_of(each.get("addr")), "bus": each.get("bus")} for each in document.get("expanders") or []]
    found = {"display_pins": (pins_of(document.get("pins"), DISPLAY_PIN_ROLES), ["pins"]),
             "touch_pins": (touch_pins, [f"touch.{role}" for role in touch_pins]),
             "i2c_buses": (reference_buses(document), ["i2c"]), "expanders": (expanders, ["expanders"]),
             "battery": (battery_value(document.get("battery")), ["battery"]),
             "aux_pins": (reference_auxiliary_pins(document), ["buttons", "leds", "power_enable", "sd"])}
    return {name: claim(value, paths) for name, (value, paths) in found.items() if value}


def reference_none_claims(document):
    """A reference entry's `none: {touch: words, ...}`: a vendor statement that the board has no such part, cited at `none.<key>`."""
    stated = document.get("none") if isinstance(document.get("none"), dict) else {}
    return {name: claim(FACTS[name], [f"none.{key}"], none=True) for key in stated if key in NONE_FACTS for name in NONE_FACTS[key]}


def reference_claims(document):
    blocks = {key: block_of(document, key) for key in ("panel", "touch", "module")}
    claims = {name: claim(holder[key], [f"{block}.{key}" if block else key])
              for name, block, key in REFERENCE_SCALARS for holder in [blocks[block] if block else document] if usable(name, holder.get(key))}
    controllers = blocks["panel"].get("controller")
    controllers = controllers if isinstance(controllers, list) else [controllers]
    if all(isinstance(each, str) for each in controllers):
        claims["display_controller"] = claim("+".join(controllers), ["panel.controller"])
    return {**claims, **reference_touch_claims(blocks["touch"]), **reference_structured_claims(document, blocks["touch"]),
            **reference_none_claims(document)}


def reference_facts(row):
    """Every fact a reference entry states, a value or (under `none:`) an explicit none; absent stays unknown."""
    facts = {}
    for name, each in reference_claims(row.document).items():
        sources, manual = row.cite(each["paths"])
        facts[name] = stated(each["value"], sources, True, "reference", none=each["none"], manual=manual)
    return facts


# ---- the merge ----

def tokens(text):
    return {token for token in re.split(r"[/+,]", str(text).lower().replace(" ", "")) if token}


def pin_differences(mine, theirs):
    keys = [key for key in mine if key in theirs and mine[key] != theirs[key]]
    return ({key: mine[key] for key in keys}, {key: theirs[key] for key in keys}) if keys else None


def part_differences(mine, theirs):
    def by_address(buses):
        return {(bus["sda"], bus["scl"], address): part["part"] for bus in buses for part in bus["parts"] for address in part["addr"][:1]}
    first, second = by_address(mine), by_address(theirs)
    keys = [key for key in first if key in second and not tokens(first[key]) & tokens(second[key])]
    return ({str(key): first[key] for key in keys}, {str(key): second[key] for key in keys}) if keys else None


def differences(name, mine, theirs):
    """What the two layers state differently for a fact, as (curated part, reference part), or None."""
    if name in ("chip", "display_bus", "display_controller", "touch_part"):
        return None if tokens(mine) & tokens(theirs) else (mine, theirs)
    if name in ("flash_mb", "psram_mb", "display_width", "display_height"):
        return None if mine == theirs else (mine, theirs)
    if name == "touch_addr":
        return None if set(mine) & set(theirs) else (mine, theirs)
    if name in ("display_pins", "touch_pins"):
        return pin_differences(mine, theirs)
    return part_differences(mine, theirs) if name == "i2c_buses" else None


def contradiction(name, mine, theirs):
    """What two layers that both state a fact say differently, as (curated part, reference part), or None; a none against a value differs."""
    if "unknown" in (mine["state"], theirs["state"]):
        return None
    if mine["state"] == theirs["state"]:
        return differences(name, mine["value"], theirs["value"]) if mine["state"] == "value" else None
    return tuple("none" if each["state"] == "none" else each["value"] for each in (mine, theirs))


def merge_facts(curated, primary):
    """The record's facts: the curated value where it states one, else the reference's; and what the two state differently."""
    facts, disagreements = {}, []
    for name in FACTS:
        mine, theirs = curated.get(name, UNKNOWN), primary.get(name, UNKNOWN)
        facts[name] = mine if mine["state"] != "unknown" else theirs
        found = contradiction(name, mine, theirs)
        if found:
            disagreements.append({"field": name, "curated": {"value": found[0], "source": mine["source"]},
                                  "reference": {"value": found[1], "source": theirs["source"]}, "override": None})
    return facts, disagreements


def apply_overrides(facts, disagreements, overrides):
    """Attach each override's reason to the fact and to the disagreement it explains; an incomplete one is left for the checks."""
    for each in overrides:
        why = {"reason": each.get("reason"), "source": each.get("source")}
        fact = facts.get(each.get("field"))
        if fact and fact["state"] != "unknown":
            fact["override"] = why
        for disagreement in disagreements:
            if disagreement["field"] == each.get("field"):
                disagreement["override"] = why


def revision_records(board, rows, facts, primary):
    """A board file's `revisions`, each with its own controller and what its linked reference row states differently (the default revision's row is the record's own)."""
    revisions = []
    for index, item in enumerate(board.document.get("revisions") or []):
        if not isinstance(item, dict) or "id" not in item:
            continue
        row = rows.get(normal(item["reference"])) if item.get("reference") else None
        own = {"display_controller": stated(item["controller"], board.cite([f"revisions[{index}].controller"]), True, "curated")} if item.get("controller") else {}
        for name, fact in (reference_facts(row) if row and row is not primary else {}).items():
            if name not in own and (facts[name]["state"] == "unknown" or differences(name, facts[name]["value"], fact["value"])):
                own[name] = fact
        revisions.append({"id": item["id"], "reference": item.get("reference"), "detect": item.get("detect"), "facts": own})
    return revisions


def default_revision(document, controller):
    """The board file's revision whose controller is the one its `panel:` names, else None."""
    for item in document.get("revisions") or []:
        if isinstance(item, dict) and controller and item.get("controller") and tokens(controller) & tokens(item["controller"]):
            return item
    return None


def alias_names(identifier, rows, board):
    """Names that resolve to a record: merged row ids, a board file's `aliases`, and the rows' own id-shaped names."""
    names = {row.document["id"] for row in rows} | {str(each) for each in (board.document.get("aliases") if board else None) or []}
    for row in rows:
        names |= {str(each) for each in row.document.get("aliases") or [] if IDENTIFIER.fullmatch(str(each))}
    return names - {identifier}


def label_names(rows):
    return {str(each) for row in rows for each in row.document.get("aliases") or [] if not IDENTIFIER.fullmatch(str(each))}


def resolve_names(drafts):
    """Move a name that would resolve to two records (or equals another record's id) from aliases to labels."""
    owners = {}
    for draft in drafts:
        for name in draft["aliases"] | {draft["id"]}:
            owners.setdefault(normal(name), set()).add(draft["id"])
    for draft in drafts:
        keep = {name for name in draft["aliases"] if owners[normal(name)] == {draft["id"]}}
        draft["labels"] = sorted(draft["labels"] | (draft["aliases"] - keep))
        draft["aliases"] = sorted(keep, key=lambda name: (normal(name), name))


def first_of(rows, key):
    return next((row.document[key] for row in rows if row.document.get(key)), None)


def primary_row(board, identifier, rows, controller):
    """The reference row that is the record's own: the default revision's, else the one with the record's id."""
    by_name = {normal(row.document["id"]): row for row in rows}
    chosen = default_revision(board.document, controller) if board else None
    linked = by_name.get(normal(chosen["reference"])) if chosen and chosen.get("reference") else None
    return linked or by_name.get(normal(identifier)) or (rows[0] if not board and rows else None)


def draft_record(identifier, board, rows):
    """One record before alias resolution: facts, revisions, disagreements, overrides, layers."""
    document = board.document if board else {}
    curated = curated_facts(board) if board else {}
    primary = primary_row(board, identifier, rows, curated.get("display_controller", UNKNOWN)["value"])
    facts, disagreements = merge_facts(curated, reference_facts(primary) if primary else {})
    overrides = [each for each in document.get("overrides") or [] if isinstance(each, dict)]
    apply_overrides(facts, disagreements, overrides)
    by_name = {normal(row.document["id"]): row for row in rows}
    return {
        "id": identifier, "name": document.get("name") or first_of(rows, "board"), "vendor": document.get("vendor") or first_of(rows, "vendor"),
        "aliases": alias_names(identifier, rows, board), "labels": label_names(rows),
        "layers": {"curated": board.relative if board else None, "reference": sorted(row.document["id"] for row in rows)},
        "legend": board.legend if board else {}, "verified": document.get("verified") is True, "facts": facts,
        "revisions": revision_records(board, by_name, facts, primary) if board else [],
        "overrides": overrides, "disagreements": disagreements + own_disagreements(document), "documents": [],
    }


def own_disagreements(document):
    """What a board file records another source says differently from the file (not a declared fact)."""
    return [{"field": each.get("field"), "layer": "curated", "this": each.get("this"), "other": each.get("other"),
             "source": each.get("source"), "note": each.get("note")} for each in document.get("disagreements") or [] if isinstance(each, dict)]


# ---- the bundle ----

def load_boards(directory):
    files = [BoardFile(path, f"boards/{path.name}") for path in sorted(Path(directory).glob("*.yml"))]
    return [each for each in files if each.document.get("id")]


def load_rows(directory):
    paths = sorted((Path(directory) / "reference" / "boards").glob("*.yaml"))
    rows = [ReferenceRow(yaml.load(path.read_text(), Loader=LOADER), f"boards/reference/boards/{path.name}") for path in paths]
    return [row for row in rows if not row.document.get("driver_only")]   # no panel: the ranker's maps are built from this bundle (HW-155)


def link_owners(boards):
    """normal(id) -> the board file that claims it: its id, its `aliases`, a revision's `reference`."""
    owners = {}
    for board in boards:
        revisions = [each for each in board.document.get("revisions") or [] if isinstance(each, dict)]
        claims = [board.document["id"], *(board.document.get("aliases") or []), *(each["reference"] for each in revisions if each.get("reference"))]
        for each in claims:
            owners.setdefault(normal(each), board.document["id"])
    return owners


def build_records(boards, rows):
    owners = link_owners(boards)
    by_board = {board.document["id"]: [] for board in boards}
    alone = []
    for row in rows:
        owner = owners.get(normal(row.document["id"]))
        (by_board[owner] if owner else alone).append(row)
    drafts = [draft_record(board.document["id"], board, by_board[board.document["id"]]) for board in boards]
    drafts += [draft_record(row.document["id"], None, [row]) for row in alone]
    resolve_names(drafts)
    return sorted(drafts, key=lambda record: record["id"])


def name_owners(records):
    return {normal(name): record for record in records for name in [record["id"], *record["aliases"]]}


def attach_documents(records, documents):
    """Each board's links from documents.yaml, once per (kind, url); returns the names that are no board."""
    owners, unknown = name_owners(records), []
    for name, links in (documents or {}).items():
        record = owners.get(normal(name))
        unknown += [] if record else [name]
        listed = {(each["kind"], each["url"]) for each in record["documents"]} if record else set()
        for each in links if record else []:
            if (each["kind"], each["url"]) not in listed:
                listed.add((each["kind"], each["url"]))
                record["documents"].append({key: each[key] for key in ("kind", "url", "match", "revision", "applies_to") if key in each})
    for record in records:
        record["documents"].sort(key=lambda each: (each["kind"], each["url"]))
    return unknown


def attach_harvest_disagreements(records, harvest):
    owners = name_owners(records)
    for each in harvest:
        if normal(each["board"]) in owners:
            owners[normal(each["board"])]["disagreements"].append({"field": each["field"], "layer": "reference", "row": each["board"], "manual": each["manual"],
                                                                   "harvested": each["harvested"], "first_seen": each.get("first_seen")})


def summarise(records, inputs):
    counts = {state: sum(1 for record in records for fact in record["facts"].values() if fact["state"] == state) for state in STATES}
    unexplained = [each for record in records for each in record["disagreements"] if "override" in each and each["override"] is None]
    return {"boards": len(records), "aliases": sum(len(record["aliases"]) for record in records),
            "revisions": sum(len(record["revisions"]) for record in records), "facts": counts,
            "disagreements": sum(len(record["disagreements"]) for record in records), "disagreements_without_override": len(unexplained), **inputs}


def load_yaml(text):
    return yaml.load(text, Loader=LOADER)


def read_optional(path, load, default):
    return load(path.read_text()) if path.exists() else default


def build_bundle(boards_directory=None):
    directory = Path(boards_directory or ROOT / "boards")
    boards, rows = load_boards(directory), load_rows(directory)
    records = build_records(boards, rows)
    reference = directory / "reference"
    documents = (read_optional(directory / "documents.yaml", load_yaml, {}) or {}).get("boards")
    unknown = attach_documents(records, documents)
    attach_harvest_disagreements(records, read_optional(reference / "disagreements.json", json.loads, {}).get("disagreements", []))
    corpus = read_optional(reference / "corpus.yaml", load_yaml, {})
    sources = {each["key"]: {key: each[key] for key in ("repository", "commit", "licence") if key in each} for each in corpus.get("sources") or []}
    inputs = {"board_files": len(boards), "reference_entries": len(rows), "documents_for_no_board": sorted(unknown)}
    return {"format": FORMAT, "v": VERSION, "facts": list(FACTS), "sources": sources, "summary": summarise(records, inputs), "boards": records}


def bundle_text(bundle):
    """One board per line, keys sorted, so a regeneration diffs by board."""
    def dump(value):
        return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    head = ",".join(f'"{key}":{dump(value)}' for key, value in sorted(bundle.items()) if key != "boards")
    return "{" + head + ',"boards":[\n' + ",\n".join(dump(record) for record in bundle["boards"]) + "\n]}\n"


# ---- the checks ----

def fact_problems(who, name, fact):
    if fact.get("state") not in STATES:
        return [f"{who}.{name}: state {fact.get('state')!r} is not one of {', '.join(STATES)}"]
    if fact["state"] == "unknown":
        return [] if fact.get("value") is None else [f"{who}.{name}: unknown has a value {fact['value']!r}"]
    found = {"no source": not fact.get("source"), "no unverified marker": not isinstance(fact.get("unverified"), bool),
             f"none must read {FACTS[name]!r}, not {fact['value']!r}": fact["state"] == "none" and fact["value"] != FACTS[name],
             "a value fact is null": fact["state"] == "value" and fact["value"] is None}
    return [f"{who}.{name}: {what}" for what, wrong in found.items() if wrong]


def override_problems(who, record):
    problems = []
    for each in record["overrides"]:
        missing = [key for key in ("field", "value", "reason", "source") if not each.get(key)]
        held = record["facts"].get(each.get("field"), {}).get("value")
        if missing:
            problems.append(f"{who}: override {each.get('field')!r} lacks {', '.join(missing)}")
        elif each["field"] not in FACTS:
            problems.append(f"{who}: override names {each['field']!r}, which is no declared fact")
        elif held != each["value"]:
            problems.append(f"{who}: override of {each['field']} says {each['value']!r} but the record holds {held!r}")
    return problems


def revision_problems(who, record):
    ids = [each["id"] for each in record["revisions"]]
    problems = [f"{who}: revision {each} twice" for each in sorted({each for each in ids if ids.count(each) > 1})]
    for revision in record["revisions"]:
        problems += [problem for name, fact in revision["facts"].items() for problem in fact_problems(f"{who}.{revision['id']}", name, fact)]
    return problems


def record_problems(record):
    who = record["id"]
    problems = [f"{who}: facts are not the declared list"] if set(record["facts"]) != set(FACTS) else []
    for name, fact in record["facts"].items():
        problems += fact_problems(who, name, fact)
    if record["verified"]:
        problems += [f"{who}: declared verified but {name} is unknown" for name, fact in record["facts"].items()
                     if fact["state"] == "unknown" and FACTS[name] is not None]
    return problems + override_problems(who, record) + revision_problems(who, record)


def bundle_problems(bundle):
    """Everything wrong inside a bundle: untyped facts, unsourced values, bad overrides, a name resolving to two boards."""
    problems, owners = [], {}
    for record in bundle["boards"]:
        problems += record_problems(record)
        for name in [record["id"], *record["aliases"]]:
            owners.setdefault(normal(name), set()).add(record["id"])
    problems += [f"name {name} resolves to {', '.join(sorted(ids))}" for name, ids in sorted(owners.items()) if len(ids) > 1]
    return problems + [f"documents.yaml lists {name}, which is no board" for name in bundle["summary"]["documents_for_no_board"]]


def view(record):
    """The flat scan view of a record: a fact's value, None while unknown. Unknown never becomes 0, [] or "none"."""
    return {name: fact["value"] if fact["state"] != "unknown" else None for name, fact in record["facts"].items()}


def find(bundle, identifier):
    return name_owners(bundle["boards"]).get(normal(identifier))


def stale(bundle_path=None, boards_directory=None):
    """None when the committed bundle is what the sources build, else a sentence saying where it differs."""
    path = Path(bundle_path or ROOT / "boards" / "board-data.json")
    built = bundle_text(build_bundle(boards_directory))
    if not path.exists():
        return f"{path.name} is missing"
    committed = path.read_text()
    if committed == built:
        return None
    old, new = committed.splitlines(), built.splitlines()
    first = next((index for index, (before, after) in enumerate(zip(old, new)) if before != after), min(len(old), len(new)))
    return f"{path.name} differs from its sources near line {first + 1} ({(new[first] if first < len(new) else '')[:60]})"


def main():
    parser = argparse.ArgumentParser(description="Merge the board files and the reference corpus into boards/board-data.json.")
    parser.add_argument("--check", action="store_true", help="exit 1 when the committed bundle differs from its sources")
    parser.add_argument("--show", metavar="ID", help="print one board's record, by id or alias")
    arguments = parser.parse_args()
    bundle = build_bundle()
    problems = bundle_problems(bundle)
    if problems:
        print("\n".join(problems), file=sys.stderr)
        return 1
    if arguments.show:
        record = find(bundle, arguments.show)
        print(json.dumps(record, indent=1, sort_keys=True) if record else f"no board {arguments.show}")
        return 0 if record else 1
    if arguments.check:
        reason = stale()
        print(f"boardview: {reason} - run python3 tools/boardview.py" if reason else "boardview: boards/board-data.json is current")
        return 1 if reason else 0
    (ROOT / "boards" / "board-data.json").write_text(bundle_text(bundle))
    print("boardview:", json.dumps(bundle["summary"], sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
