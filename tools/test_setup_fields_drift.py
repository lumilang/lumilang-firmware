#!/usr/bin/env python3
"""
@req HW-149

panel/main/panel_setup.c's FIELDS table (generated into setup_fields.inc) and lumilang-tools' setup_fields.json describe the same setup line: the same keys
in the same order, each with the same kind, struct member, slot count or buffer size, confirm class and capability;
the words, NVS keys and capabilities the schema names are in the sources that read them. A finding is a drift.

    python3 tools/test_setup_fields_drift.py            run the drift check, then show that it can fail
    python3 tools/test_setup_fields_drift.py --report   print the findings and exit 1 on any; run no test
"""
import json
import re
import sys
from pathlib import Path

import setupfields

ROOT = Path(__file__).resolve().parent.parent
MAIN = ROOT / "panel" / "main"
SCHEMA = ROOT / "lumilang-tools" / "packages" / "board-fingerprint" / "setup_fields.json"
SLOTS = ROOT / "components" / "board_io" / "include" / "board_io_backlight_slot.h"  # the same generator's second output
TABLE = MAIN / "setup_fields.inc"  # tools/setupfields.py's output: the FIELDS table panel_setup.c includes
CAP_MARKER = re.compile(r"@lumilang-cap (setup_[a-z0-9_]+)")
CALL = re.compile(r"SETUP_(FIELD|TEXT)\(")
BUFFER_KINDS = ("shape", "epd", "path", "pixel_by", "copy")  # words kept as text in a char array
WORD_KINDS = ("bus", *BUFFER_KINDS)
SIZED_KINDS = {"str": "size", "list": "count", "fit": "count", "rgb": "count"}
# Named by the schema, carried by no @lumilang-cap marker yet; one the panel announces is a finding, so the set only shrinks.
PENDING_CAPS: set[str] = set()


def balanced(text, start):
    depth, at = 0, start
    while True:
        depth += text[at] == "("
        depth -= text[at] == ")"
        at += 1
        if depth == 0:
            return text[start:at]


def split_top(text):
    parts, depth, current = [], 0, ""
    for char in text:
        if char == "," and depth == 0:
            parts.append(current.strip())
            current = ""
            continue
        depth += char == "("
        depth -= char == ")"
        current += char
    return [*parts, current.strip()]


def panel_rows(source, header):
    """panel_setup.c's FIELDS: [{key, kind, member, count, confirm, caps}] in table order; count is a number or a buffer's size."""
    sizes = {found[1]: int(found[2]) for found in re.finditer(r"\bchar\s+(\w+)\[(\d+)\]", header)}
    start = source.index("static const setup_field_t FIELDS[] = {")
    block = source[start:source.index("\n};", start)]
    rows = []
    for call in CALL.finditer(block):
        arguments = balanced(block, call.end() - 1)
        args = split_top(arguments[1:-1])
        if call[1] == "TEXT":
            confirm_class, key, member = args
            kind, count = "F_STR", f"sizeof(((panel_config_t *) 0)->{member})"
        else:
            confirm_class, key, kind, member, count = args
        sized = re.search(r"->(\w+)\)", count)
        rest = block[call.end() - 1 + len(arguments):block.find("\n", call.end())]
        markers = [] if CALL.search(rest) else CAP_MARKER.findall(rest)
        rows.append({"key": key.strip('"'), "kind": kind[2:].lower(), "member": member, "count": sizes[sized[1]] if sized else int(count),
                     "confirm": "confirm" if confirm_class == "SETUP_CONFIRM" else "free", "caps": set(markers)})
    return rows


def key_findings(rows, fields):
    keys, schema_keys = [row["key"] for row in rows], [field["key"] for field in fields]
    out = [f"{key}: in panel_setup.c, not in the schema" for key in sorted(set(keys) - set(schema_keys))]
    out += [f"{key}: in the schema, not in panel_setup.c" for key in sorted(set(schema_keys) - set(keys))]
    if set(keys) == set(schema_keys) and keys != schema_keys:
        out.append("the keys are the same but their order differs: " + ", ".join(key for key, wanted in zip(keys, schema_keys) if key != wanted))
    return out


def row_findings(row, field):
    """One key's kind, member, class, slot count or size, and the words that must fit its buffer."""
    compared = [("kind", row["kind"], field["kind"]), ("member", row["member"], field["member"]), ("confirm class", row["confirm"], field["confirm"])]
    if row["kind"] in SIZED_KINDS:
        compared.append((SIZED_KINDS[row["kind"]], row["count"], field.get(SIZED_KINDS[row["kind"]])))
    out = [f"{row['key']}: {what} is {got} in panel_setup.c and {want} in the schema" for what, got, want in compared if got != want]
    if row["kind"] in BUFFER_KINDS:
        out += [f"{row['key']}: the word {word} does not fit its {row['count']}-byte buffer" for word in field["words"] if len(word) >= row["count"]]
    return out


def cap_findings(rows, fields):
    announced = {cap for row in rows for cap in row["caps"]}
    named = {field["key"]: {cap for cap in [field["cap"], *field.get("word_caps", {}).values()] if cap != "baseline"} for field in fields}
    out = []
    for row in rows:
        wanted = named.get(row["key"], set())
        out += [f"{row['key']}: the schema names {cap}, no @lumilang-cap marker carries it" for cap in sorted(wanted - row["caps"] - PENDING_CAPS)]
        if row["caps"] - wanted:
            out.append(f"{row['key']}: panel_setup.c announces {sorted(row['caps'])}, the schema {sorted(wanted) or 'baseline'}")
    return out + pending_findings(announced, fields)


def pending_findings(announced, fields):
    schema_caps = {cap for field in fields for cap in [field["cap"], *field.get("word_caps", {}).values()]}
    out = [f"{cap}: the panel announces it now, so it leaves PENDING_CAPS" for cap in sorted(PENDING_CAPS & announced)]
    return out + [f"{cap}: PENDING_CAPS names a capability the schema does not" for cap in sorted(PENDING_CAPS - schema_caps)]


def source_findings(fields, literals, config_source):
    """The words the schema lists are string literals the panel compiles; its NVS keys are names panel_config.c stores."""
    out = []
    for field in fields:
        if field["kind"] in WORD_KINDS:
            out += [f"{field['key']}: the word {word} is in no string literal the panel compiles" for word in field["words"] if word not in literals]
        names = field["nvs"]
        prefix = names[0].rstrip("0123456789")
        numbered = len(names) > 1 and all(re.fullmatch(re.escape(prefix) + r"\d+", name) for name in names)
        stored = {prefix + "%d": f'record_list(sink, "{prefix}",'} if numbered else {name: f'"{name}"' for name in names}
        out += [f"{field['key']}: NVS key {name} is not in panel_config.c" for name, text in stored.items() if text not in config_source]
    return out


def findings(source, header, config_source, other_sources, schema):
    """Every disagreement between the C table (and what reads its words and NVS keys) and the schema, as sentences."""
    rows, fields = panel_rows(source, header), schema["fields"]
    out = key_findings(rows, fields)
    by_key = {field["key"]: field for field in fields}
    for row in rows:
        if row["key"] in by_key:
            out += row_findings(row, by_key[row["key"]])
    literals = {found[1] for text in (source, *other_sources) for found in re.finditer(r'"([^"\\]{1,24})"', text)}
    return out + cap_findings(rows, fields) + source_findings(fields, literals, config_source)


def slot_findings(schema, header, page, readers):
    """The backlight slot of each bus: the generated header is the schema's, the page's table is, and no reader keeps a number of its own (HW-154)."""
    out = [] if header == setupfields.render_slots(schema) else ["board_io_backlight_slot.h is not what the generator writes from the schema"]
    table = re.search(r"const BACKLIGHT_SLOT = \{([^}]*)\}", page)
    page = {bus: int(slot) for bus, slot in re.findall(r"(\w+)\s*:\s*(\d+)", table.group(1))} if table else {}
    out += [f"fpflow.js BACKLIGHT_SLOT {bus} reads {page.get(bus)}, the schema says {slot}" for bus, slot in schema["backlight_slot"].items() if page.get(bus) != slot]
    for name, text in readers.items():
        body = re.search(r"\w+_backlight_slot\([^)]*\)\s*\{.*?\n\}", text, re.S)
        if not body or re.search(r"return\s+\d", body.group(0)):
            out.append(f"{name} keeps a backlight slot number of its own")
    return out


def field_of(doc, key):
    return next(field for field in doc["fields"] if field["key"] == key)


# Each is a slip a developer makes: the schema edited alone, or the C table.
SCHEMA_SLIPS = [
    ("a key added to the schema alone", "extra: in the schema, not in panel_setup.c", lambda doc: doc["fields"].append({**field_of(doc, "bgr"), "key": "extra"})),
    ("a key removed from the schema", "bgr: in panel_setup.c, not in the schema", lambda doc: doc["fields"].remove(field_of(doc, "bgr"))),
    ("a changed confirm class", "invert: confirm class", lambda doc: field_of(doc, "invert").update(confirm="confirm")),
    ("a changed kind", "sig: kind", lambda doc: field_of(doc, "sig").update(kind="int")),
    ("a changed slot count", "sig: count", lambda doc: field_of(doc, "sig").update(count=7)),
    ("a changed buffer size", "id: size", lambda doc: field_of(doc, "id").update(size=33)),
    ("a word longer than its buffer", "rotby: the word controller-and-more does not fit", lambda doc: field_of(doc, "rotby")["words"].append("controller-and-more")),
    ("a changed struct member", "w: member", lambda doc: field_of(doc, "w").update(member="height")),
    ("a swapped order", "order differs", lambda doc: doc["fields"].insert(0, doc["fields"].pop(5))),
    ("a capability only the C table names", "pxa: panel_setup.c announces", lambda doc: field_of(doc, "pxa").update(cap="baseline")),
    ("a capability only the schema names", "bgr: the schema names setup_bgr", lambda doc: field_of(doc, "bgr").update(cap="setup_bgr")),
    ("a word the panel does not read", "the word spare", lambda doc: field_of(doc, "bus")["words"].append("spare")),
    ("an NVS key the panel does not store", "NVS key nowhere", lambda doc: field_of(doc, "w").update(nvs=["nowhere"])),
    ("a numbered NVS group the panel does not store", "zz%d", lambda doc: field_of(doc, "keys").update(nvs=[f"zz{slot}" for slot in range(6)])),
]
SOURCE_SLIPS = [
    ("a key added to the C table alone", "zzz: in panel_setup.c",
     lambda source: source.replace('SETUP_FIELD(SETUP_FREE, "bgr", F_BOOL, bgr, 1),', 'SETUP_FIELD(SETUP_FREE, "bgr", F_BOOL, bgr, 1), SETUP_FIELD(SETUP_FREE, "zzz", F_BOOL, bgr, 1),')),
    ("a capability the C table announces that the schema does not", "setup_zzz",
     lambda source: source.replace("@lumilang-cap setup_pxa", "@lumilang-cap setup_zzz")),
]
failures = []


def check(what, ok, detail=""):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}" + (f"  - {detail}" if detail and not ok else ""))
    if not ok:
        failures.append(what)


def slot_checks(schema, config_source):
    """The backlight slot findings on the tree as it is, and each shown able to fail."""
    page = (ROOT / "tools" / "fpflow.js").read_text()
    slots = (SLOTS.read_text(), page, {"panel_config.c": config_source, "logic.c": (ROOT / "probe" / "main" / "logic.c").read_text()})
    check("the backlight slot of each bus is the schema's in the header, the page and both firmwares", not slot_findings(schema, *slots), "; ".join(slot_findings(schema, *slots)))
    moved = json.loads(json.dumps(schema))
    moved["backlight_slot"]["dsi"] = 5
    check("a slot changed in the schema alone is named", any("dsi" in finding for finding in slot_findings(moved, *slots)))
    check("a page table that lost a bus is named", any("qspi" in finding for finding in slot_findings(schema, slots[0], page.replace("qspi: 7, ", ""), slots[2])))
    check("a firmware keeping its own number is named", any("logic.c" in finding for finding in slot_findings(schema, slots[0], page, {"logic.c": "int pl_backlight_slot(int bus)\n{\n    return 5;\n}\n"})))


def main():
    source, header, config_source = TABLE.read_text(), (MAIN / "panel.h").read_text(), (MAIN / "panel_config.c").read_text()
    others, schema = [(MAIN / "panel_setup.c").read_text(), (MAIN / "pixel_fix.c").read_text()], json.loads(SCHEMA.read_text())
    found = findings(source, header, config_source, others, schema)
    if "--report" in sys.argv:
        print("\n".join(found) or "no drift")
        return 1 if found else 0
    check("panel_setup.c's FIELDS and setup_fields.json agree", not found, "; ".join(found))
    check("setup_fields.inc is what the generator writes from the schema", setupfields.render(schema) == source)
    rows = panel_rows(source, header)
    check("the table reads: the first key is id, the last part, and pxa carries its capability",
          rows[0]["key"] == "id" and rows[-1]["key"] == "part" and next(row for row in rows if row["key"] == "pxa")["caps"] == {"setup_pxa"})
    for what, expected, edit in SCHEMA_SLIPS:
        doc = json.loads(json.dumps(schema))
        edit(doc)
        check(f"{what} is named", any(expected in finding for finding in findings(source, header, config_source, others, doc)), expected)
    slot_checks(schema, config_source)
    stale = json.loads(json.dumps(schema))
    field_of(stale, "bgr")["help"] += " and more"
    check("a schema edited without `setupfields.py write` leaves the table stale", setupfields.render(stale) != source)
    for what, expected, edit in SOURCE_SLIPS:
        check(f"{what} is named", any(expected in finding for finding in findings(edit(source), header, config_source, others, schema)), expected)
    print(f"\n{len(failures)} failed" if failures else "\nall passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
