#!/usr/bin/env python3
"""sizerecords - the one shape and the one formatter of every flash and RAM figure the size tools print. @req CAP-9

    python3 tools/sizerecords.py render FILE [--format human|json]   a records file (or a size report) as a table or JSON
    python3 tools/sizerecords.py selftest

A record is {"chip", "metric", "part"?, "base"?, "head", "delta"?, "object_bytes"?}: keys in that order, every size an
integer number of bytes, no units or separators in the JSON. No `part` is a total. Metrics, in this order: flash (code
plus read-only data), flash_code, flash_rodata, lumilang (the engine, liblumilang: tools/lumilangcensus.py) and lumilang_code (its
executable sections alone, a total: the rest of lumilang is data), firmware (the lumilang-remote plugin and main's plug glue:
tools/firmwarecensus.py), lvgl (tools/lvglcensus.py) and lvgl_code (the same), other (flash less the three), iram_code,
dram_static, image_bytes (tools/imagebudget.py); shader is the paint shader, a part per kind (tools/shader_census.py); lvgl_unreached is the LVGL flash no caller outside LVGL reaches
(lvglcensus measure only). The Android app's are library_text, library_rodata and library_file (a native library's `.text`, `.rodata` and whole
file; the chip is `android-<ABI>`, the part the library) and apk_file (the APK, chip `android`): tools/android_sizes.py. LumiLang-minimal's are
minimal_flash and minimal_ram (the engine and its LVGL alone at the shipped optimisation, chip `esp32c3` or `esp32s3`), their `_size` twins at -Os and minimal_flash_ha (the Home Assistant cards build): tools/lumilangmin.py. LumiLang, firmware and LVGL records with a `part` are a
source file or an LVGL module. `object_bytes` is a part's sections at the size its objects hold them. The human table
and the JSON are rendered from the same list, never parsed from each other.
"""
import argparse
import json
import re
import sys
from pathlib import Path

KEYS = ("chip", "metric", "part", "base", "head", "delta", "object_bytes")
METRICS = ("flash", "flash_code", "flash_rodata", "lumilang", "lumilang_code", "firmware", "lvgl", "lvgl_code", "lvgl_unreached",
           "other", "iram_code", "dram_static", "image_bytes", "shader", "library_text", "library_rodata", "library_file", "apk_file",
           "minimal_flash", "minimal_flash_size", "minimal_flash_ha", "minimal_ram", "minimal_ram_size")
CHIPS = ("esp32s3", "esp32p4", "esp32p4-rev3", "esp32c3-4mb", "esp32s3-4mb", "esp32s3-4mb-quad", "esp32-4mb")
SIZES = ("base", "head", "delta", "object_bytes")
HEADINGS = {"base": "base", "head": "head", "delta": "delta", "object_bytes": "object"}


def record(chip, metric, head, part=None, base=None, object_bytes=None):
    """One record in key order; delta is head less base when there is a base."""
    found = {"chip": chip, "metric": metric, "part": part, "base": base, "head": head,
             "delta": None if base is None else head - base, "object_bytes": object_bytes}
    for key in SIZES:
        if found[key] is not None and not isinstance(found[key], int):
            raise ValueError(f"{chip}/{metric}/{part}: {key} {found[key]!r} is not a whole number of bytes")
    return {key: found[key] for key in KEYS if found[key] is not None}


def part_records(chip, metric, parts):
    """The total of {part: bytes} and each part, as records."""
    return [record(chip, metric, sum(parts.values()))] + [record(chip, metric, size, part=part) for part, size in parts.items()]


def image_records(chip, figures):
    """imagebudget's figures of one image as records, with flash = code + read-only data."""
    rows = [record(chip, "flash", figures["flash_code"] + figures["flash_rodata"])]
    return rows + [record(chip, metric, figures[metric]) for metric in METRICS if metric in figures]


def chip_of(build_directory):
    """The target a build directory is of: panel/sets/<target>/<set>/build, else the directory's own name."""
    path = Path(build_directory).resolve()
    return path.parent.parent.name if path.name == "build" and path.parent.parent.parent.name == "sets" else path.name


def add_format(parser):
    """The measure commands' output flags: --format human|json, and --json as its old spelling."""
    parser.add_argument("--format", choices=("human", "json"), default="human")
    parser.add_argument("--json", action="store_const", const="json", dest="format", help="the same as --format json")


def order(records):
    """Chip, then metric, a total before its parts, the parts largest first."""
    def key(row):
        chip, metric = row["chip"], row["metric"]
        return (CHIPS.index(chip) if chip in CHIPS else len(CHIPS), chip,
                METRICS.index(metric) if metric in METRICS else len(METRICS), metric,
                "part" in row, -row["head"], row.get("part", ""))
    return sorted(records, key=key)


def bytes_text(value, signed=False):
    return f"{value:+,} B" if signed else f"{value:,} B"


def human(records):
    """A markdown table: the size columns only where a record has them."""
    rows = order(records)
    sizes = [key for key in SIZES if any(key in row for row in rows)]
    out = ["| chip | metric | part | " + " | ".join(HEADINGS[key] for key in sizes) + " |",
           "|---|---|---|" + "---:|" * len(sizes)]
    for row in rows:
        cells = [bytes_text(row[key], key == "delta") if key in row else "" for key in sizes]
        out.append(f"| {row['chip']} | {row['metric']} | {row.get('part', '(total)')} | " + " | ".join(cells) + " |")
    return "\n".join(out)


def render(records, output="human"):
    if output == "json":
        return json.dumps(order(records), indent=1)
    return human(records)


def table_numbers(text):
    """{(chip, metric, part): {size key: bytes}} read back out of a human table: the selftest's round trip only."""
    lines = [line for line in text.splitlines() if line.startswith("|")]
    heads = [cell.strip() for cell in lines[0].strip("|").split("|")]
    sizes = {index: key for index, head in enumerate(heads) for key, title in HEADINGS.items() if head == title}
    found = {}
    for line in lines[2:]:
        cells = [cell.strip() for cell in line.strip("|").split("|")]
        part = None if cells[2] == "(total)" else cells[2]
        found[(cells[0], cells[1], part)] = {key: int(re.sub(r"[ ,B]", "", cells[index]))
                                             for index, key in sizes.items() if cells[index]}
    return found


def json_numbers(text):
    return {(row["chip"], row["metric"], row.get("part")): {key: row[key] for key in SIZES if key in row}
            for row in json.loads(text)}


def records_of(data):
    """The records of a file: a list of records, or a size report's `changes` or a figures file's `records`."""
    if isinstance(data, list):
        return data
    return data.get("changes", data.get("records", []))


def selftest():
    sample = [record("esp32s3", "lumilang", 524282, base=524190), record("esp32s3", "lumilang", 22899, part="lumilang.c", base=22891,
                                                                        object_bytes=23100),
              record("esp32s3", "lumilang", 8560, part="lumilang_words.c", base=8531), record("esp32c3-4mb", "lvgl", 300000, base=300400),
              record("esp32s3", "flash", 2400000, base=2399000), record("esp32p4", "dram_static", 90000)]
    table, data = render(sample), render(sample, "json")
    rows = json.loads(data)
    cases = [
        ("the table and the JSON carry the same numbers", table_numbers(table) == json_numbers(data)),
        ("the JSON is the records, in order", rows == order(sample)),
        ("every JSON key is in schema order", all(list(row) == [key for key in KEYS if key in row] for row in rows)),
        ("sizes in the JSON are integers", all(isinstance(row[key], int) for row in rows for key in SIZES if key in row)),
        ("a chip's flash comes before its lumilang total, the total before its parts, parts largest first",
         [(row["metric"], row.get("part")) for row in rows if row["chip"] == "esp32s3"]
         == [("flash", None), ("lumilang", None), ("lumilang", "lumilang.c"), ("lumilang", "lumilang_words.c")]),
        ("delta is head less base", rows[0]["delta"] == 1000),
        ("the table says the unit and the sign", "+1,000 B" in table and "| 90,000 B |" in table),
        ("a size that is not whole bytes is refused", _refuses(lambda: record("c", "flash", 1.5))),
    ]
    bad = [name for name, ok in cases if not ok]
    for name in bad:   # stderr, and an annotation: CI discards this selftest's stdout, where a failure would exit 1 saying nothing
        print(f"::error::sizerecords selftest: BAD {name}", file=sys.stderr)
    print(f"sizerecords selftest: {len(cases) - len(bad)}/{len(cases)} ok", file=sys.stderr if bad else sys.stdout)
    return 1 if bad else 0


def _refuses(function):
    try:
        function()
    except ValueError:
        return True
    return False


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    shown = commands.add_parser("render")
    shown.add_argument("file")
    shown.add_argument("--format", choices=("human", "json"), default="human")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    if arguments.command == "selftest":
        return selftest()
    print(render(records_of(json.loads(Path(arguments.file).read_text())), arguments.format))
    return 0


if __name__ == "__main__":
    sys.exit(main())
