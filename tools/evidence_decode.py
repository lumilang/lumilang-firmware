#!/usr/bin/env python3
"""evidence_decode - read a board's saved evidence report (the flashing page's `evidence/2`) as the board's own facts.

    python3 tools/evidence_decode.py REPORT.json [--elf panel.elf] [--addr2line TOOL]

Prints, in this order: NVS keys per namespace (a value the page kept back is said to be), the otadata state (the slot the
bootloader picks, pending verify, aborted), the version fields of each app slot, and the serial log, with every `Backtrace:` line decoded
against --elf when the ELF's sha256 begins with the log's `ELF file SHA256:` line. Another ELF is refused in one line. Exit 0 read, 2 refused.

@req WEB-103
"""
import argparse
import hashlib
import json
import re
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import backtrace  # noqa: E402

OTA_STATES = {0: "new", 1: "pending verify", 2: "valid", 3: "invalid", 4: "aborted", 0xFFFFFFFF: "undefined"}
APP_DESCRIPTION_MAGIC = 0xABCD5432
APP_DESCRIPTION_AT = 0x20
SHA_LINE = re.compile(r"ELF file SHA256:\s*([0-9a-fA-F]+)")
BACKTRACE_LINE = re.compile(r"^\s*Backtrace:(.*)$")
FAULT_LINE = re.compile(r"fault: \{")   # the panel's crash guard: a JSON line that names its own ELF


def nvs_lines(nvs):
    if nvs is None:
        return ["NVS: not in the report"]
    if "entries" not in nvs:
        return [f"NVS: not read ({nvs.get('why', 'no reason given')})"]
    lines = [f"NVS: {nvs['size']} bytes, {len(nvs['entries'])} keys"]
    namespaces = {}
    for entry in nvs["entries"]:
        namespaces.setdefault(entry["namespace"], []).append(entry)
    for namespace in sorted(namespaces):
        lines.append(f"  {namespace}")
        for entry in sorted(namespaces[namespace], key=lambda row: row["key"]):
            shown = "not sent" if entry.get("dropped") else repr(entry["value"]) if entry["type"] == "string" else entry["value"]
            lines.append(f"    {entry['key']} ({entry['type']}) = {shown}")
    return lines


def ota_entry(hex_text):
    raw = bytes.fromhex(hex_text)
    sequence, = struct.unpack_from("<I", raw, 0)
    state, checksum = struct.unpack_from("<II", raw, 24)
    return {"sequence": sequence, "state": state, "valid": sequence != 0xFFFFFFFF and checksum == zlib.crc32(raw[:4], 0xFFFFFFFF)}


def otadata_lines(flash):
    otadata = flash.get("otadata")
    if otadata is None:
        return ["otadata: not in the report"]
    if "entries" not in otadata:
        return [f"otadata: not read ({otadata.get('why', 'no reason given')})"]
    slots = [row["label"] for row in flash["table"]["entries"] if row["type"] == 0 and row["subtype"] >= 0x10] if "entries" in flash["table"] else []
    entries = [ota_entry(text) for text in otadata["entries"]]
    lines = ["otadata:"]
    for index, entry in enumerate(entries):
        state = OTA_STATES.get(entry["state"], f"unknown {entry['state']:#x}")
        lines.append(f"  sector {index}: sequence {entry['sequence']:#x}, state {state}, {'checksum good' if entry['valid'] else 'not valid (erased or checksum wrong)'}")
    live = [entry for entry in entries if entry["valid"]]
    if not live or not slots:
        lines.append("  the bootloader picks: the factory or first app slot (no valid entry)" if not live else "  the bootloader picks: unknown (no ota slots in the table)")
        return lines
    best = max(live, key=lambda entry: entry["sequence"])
    lines.append(f"  the bootloader picks: {slots[(best['sequence'] - 1) % len(slots)]} (sequence {best['sequence']}, {OTA_STATES.get(best['state'], 'unknown')})")
    return lines


def app_description(header_hex):
    raw = bytes.fromhex(header_hex)
    if len(raw) < APP_DESCRIPTION_AT + 256 or raw[0] != 0xE9:
        return None
    if struct.unpack_from("<I", raw, APP_DESCRIPTION_AT)[0] != APP_DESCRIPTION_MAGIC:
        return None
    text = lambda start, size: raw[start:start + size].split(b"\0")[0].decode("ascii", "replace")  # noqa: E731
    base = APP_DESCRIPTION_AT
    return {"version": text(base + 16, 32), "project": text(base + 48, 32), "built": text(base + 80, 16) + " " + text(base + 96, 16),
            "idf": text(base + 112, 32), "elf": raw[base + 144:base + 176].hex()}


def describe(found):
    if not found["project"]:
        return f"another firmware (its name is not sent), IDF {found['idf']}"
    return f"{found['project']} {found['version']}, built {found['built']}, IDF {found['idf']}, ELF sha256 {found['elf'][:16]}"


def slot_lines(flash):
    lines = ["app slots:"]
    for slot in flash.get("slots", []):
        if "header" not in slot:
            lines.append(f"  {slot['label']} at {slot['offset']:#x}: not read ({slot.get('why')})")
            continue
        found = app_description(slot["header"])
        if found is None:
            lines.append(f"  {slot['label']} at {slot['offset']:#x}: no app image here")
            continue
        lines.append(f"  {slot['label']} at {slot['offset']:#x}: {describe(found)}")
    return lines + ([] if flash.get("slots") else ["  none in the report"])


def elf_sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def serial_lines(serial, elf, tool):
    if not serial:
        return ["serial: no boot log in the report"]
    lines = [f"serial: {serial['seconds']} s, {serial['lines']} lines kept, {serial['dropped']} dropped", ""]
    sha = SHA_LINE.search(serial["text"])   # the panic prints it after the backtrace, so the whole log is searched
    named = sha.group(1).lower() if sha else None
    for text in serial["text"].split("\n"):
        lines.append(text)
        guard = FAULT_LINE.search(text)
        if not (guard or BACKTRACE_LINE.match(text)):
            continue
        addresses, own = backtrace.parse(text)
        wanted = (own or named) if guard else named
        if elf is None:
            lines.append("  (no --elf: addresses left undecoded" + (f"; the ELF to give begins {wanted}" if wanted else "") + ")")
        elif wanted and not elf_sha(elf).startswith(wanted.lower()):
            lines.append(f"  (not decoded: the log names ELF {wanted}, {elf} is {elf_sha(elf)[:len(wanted)]})")
        elif addresses:
            lines += ["  " + row for row in backtrace.decode(backtrace.addr2line(backtrace.machine(elf), tool), elf, addresses)]
    return lines


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("report", help="the saved report (JSON), or - for standard input")
    parser.add_argument("--elf", help="the ELF the board ran, to decode a Backtrace line against")
    parser.add_argument("--addr2line", help="the cross addr2line to use")
    given = parser.parse_args(argv)
    try:
        report = json.load(sys.stdin if given.report == "-" else open(given.report))
    except (OSError, ValueError) as error:
        sys.exit(f"evidence_decode: cannot read {given.report}: {error}")
    if report.get("schema") not in ("evidence/1", "evidence/2"):   # /1: a row stored before 2026-12-26
        sys.exit(f"evidence_decode: {given.report} is not an evidence report")
    flash = report["flash"]
    print(f"{report['chip']}, read {report['read_seconds']} s, page {report['client'].get('version')}")
    for block in (nvs_lines(flash.get("nvs")), otadata_lines(flash), slot_lines(flash), serial_lines(report.get("serial"), given.elf, given.addr2line)):
        print("\n".join(block))
        print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
