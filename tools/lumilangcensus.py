#!/usr/bin/env python3
"""lumilangcensus - the LumiLang flash each shipped image links, per part, held to a baseline that every change to it records.

    lumilangcensus.py measure BUILD_DIR... [--format human|json]  LumiLang flash per part (tools/sizerecords.py)
    lumilangcensus.py check --built FILE [--base REV --pull N | --body FILE]
                                                  hold the images CI built to benchmarks/lumilang-usage.json
    lumilangcensus.py record --why "ID: cause" | unknown [--at SHA] TARGET/PART=BYTES...
                                                  write figures into the baseline (a raise, a saving, a new part;
                                                  0 removes a part no longer linked)
    lumilangcensus.py lower --built FILE             write only the savings into the baseline, never a raise
    lumilangcensus.py selftest                       break each rule on a made-up image and expect a refusal

LumiLang is the engine: the parts of liblumilang.a (the renderer and its .inc parts, theme, words, fonts and icon data, the
document parser luminode), the LwJSON stream parser it builds (liblwjson.a, which json_stream shares) and the port it runs on. What the panel firmware and its plugins add is not
LumiLang and is counted by firmwarecensus.py (benchmarks/firmware-usage.json) with these same commands and rules: the lumilang-remote
plugin (liblumilang_remote.a: transport, image fetch, the documents it embeds), main's plug_view.c and plug_doc.c, and
luminode_merge.c, which the renderer alone does not link (it is there for plug_doc.c). FIRMWARE_OBJECT names those objects;
a part is the firmware's when it is the source file of one, and every other part is LumiLang's, even code of it inlined
into a firmware object (luminode.h in luminode_merge.c's). No part is in both censuses.
Flash is their code, read-only data and initialised data from panel.map, each merged string or constant section at
its own size before the linker merges it (lvglcensus.map_sections: the map charges the pool to its first member).
A part is the source file a symbol is defined in by DWARF (nm -l), so a `.inc` of lumilang/engine/CLAUDE.md's layer table
is its own part; a symbol with no line is charged to its object file. Every byte lands in exactly one part. A part
or the total past its baseline by any byte fails (two builds of one tree link the same LumiLang, so main's check reads
baseline equals measured), and a change records what it adds with `record`: the cause, the change, the main commit and
the date, as imagebudget's does; a raise past 256 B also needs a `Budget:` line. One under it, or no longer linked,
only warns, and the scheduled run on main lowers it (`lower`). A debug part (the tree dump, LAB-13)
linked in an image is listed under "debug" in the baseline with its reason, or the check fails. @req CAP-9
"""
import argparse
import collections
import json
import re
import subprocess
import sys
from functools import partial
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sizerecords  # noqa: E402
from imagebudget import Refused, budget_commands, run_command, selftest_result  # noqa: E402
from imagebudget import check_why, publish, raises_unnamed, record_assignments, record_cases  # noqa: E402
# the shared check and lowering apply lvglcensus's NOISE and per-PR line, so this census takes the same ones
from lvglcensus import (NOISE, check_built, gone_modules, is_code, line_of, lower_figures, map_sections, measure_built,  # noqa: E402
                        object_files, tool_of)

ROOT = Path(__file__).resolve().parent.parent
TOTAL = "total"
LOWERED_WHY = "CAP-9: lowered to what the image links, by the scheduled run"
# The one place the two sides are told apart, by what the code is: the lumilang-remote plugin (MQTT transport, image fetch,
# the sleeper's hashes, the documents it embeds), main's glue that carries a view or a document through plug.h, and the
# tree write and merge that only that glue calls (luminode_merge.c: "linked where plug_doc.c is, so the renderer alone
# carries none of it"). Every other linked object, the engine's and its port's, is LumiLang.
FIRMWARE_OBJECT = re.compile(r"liblumilang_remote\.a\(|plug_(view|doc)\.c\.obj\)$|luminode_merge\.c\.obj\)$")
ENGINE_ARCHIVE = re.compile(r"lib(?:lumilang|lwjson)\.a\(")   # the engine and the LwJSON component it builds (lumilang/ports/esp-idf/lwjson)
# what either census reads: the engine's archives and the firmware's objects
LINKED_OBJECT = re.compile(ENGINE_ARCHIVE.pattern + "|" + FIRMWARE_OBJECT.pattern)
DEBUG_PART = re.compile(r"dump|debug")
STRING_SECTION = re.compile(r"^\.s?rodata(?:\.(.+?))?\.str\d+\.\d+$")
SECTION_PREFIX = re.compile(r"^\.(?:text|literal|iram1|iram0\.text|s?rodata|s?data|s?bss|flash\.\w+)\.(?:(?:unlikely|hot|startup)\.)?")
CLONE_SUFFIX = re.compile(r"(?:\.(?:part|isra|constprop)\.\d+|\.cold)+$")


class Census:
    """One of the two censuses this module runs: the parts it holds and the baseline that holds them."""

    def __init__(self, name, tool, baseline, firmware, column):
        self.name, self.tool, self.baseline, self.firmware, self.column = name, tool, baseline, firmware, column

    def reads(self, where):
        """Whether the nm of a linked object is needed: the firmware census reads only the firmware's objects."""
        return not self.firmware or bool(FIRMWARE_OBJECT.search(where))

    def holds(self, parts, objects):
        """The parts of {part: bytes} that are this census's, given the map names of every linked object."""
        firmware = {unit_of(where) for where in objects if FIRMWARE_OBJECT.search(where)}
        return {part: size for part, size in parts.items() if (part in firmware) == self.firmware}


LUMILANG = Census("LumiLang", "lumilangcensus", ROOT / "benchmarks" / "lumilang-usage.json", False, "part")
FIRMWARE = Census("Firmware", "firmwarecensus", ROOT / "benchmarks" / "firmware-usage.json", True, "firmware part")


def unit_of(where):
    """The object file a map name stands for, without its .obj: the part of a symbol DWARF gives no line."""
    return re.sub(r".*[/(]", "", where).rstrip(")").removesuffix(".obj")


def symbol_name(section):
    """The symbol a -ffunction-sections / -fdata-sections section holds, as nm names it (clones keep their suffix)."""
    strings = STRING_SECTION.match(section)
    return (strings.group(1) or "") if strings else SECTION_PREFIX.sub("", section)


def place(files, sources, by_symbol=False, code_only=False):
    """{part: flash bytes} of files {map name: {section: (bytes, flash)}} given sources {map name: {symbol: file}};
    by_symbol gives {part: {symbol: bytes}}. Initialised data is stored in flash; bss and other RAM-only sections are
    not LumiLang flash. code_only keeps the executable input sections (lvglcensus.is_code) and drops all data."""
    parts = collections.defaultdict(collections.Counter)
    for where, sections in files.items():
        for section, (size, flash) in sections.items():
            if (flash or section.startswith((".data", ".sdata"))) and (is_code(section) or not code_only):
                symbol = symbol_name(section)
                found = sources.get(where, {})
                part = found.get(symbol) or found.get(CLONE_SUFFIX.sub("", symbol)) or unit_of(where)
                parts[part][symbol or section] += size
    return {part: dict(symbols) if by_symbol else sum(symbols.values()) for part, symbols in parts.items()}


def symbol_sources(build_directory, nm, object_path):
    """{symbol: source file name} of an object, from the line DWARF gives its definition."""
    shown = subprocess.run([nm, "-l", "--defined-only", object_path], cwd=build_directory, capture_output=True, text=True)
    if shown.returncode:
        raise Refused(f"{nm} -l {object_path} failed: {shown.stderr.strip()[:300]}")
    found = {}
    for line in shown.stdout.splitlines():
        head, _, source = line.partition("\t")
        fields = head.split()
        if source and len(fields) >= 3:
            found[fields[2]] = Path(source.rsplit(":", 1)[0]).name
    return found


def measure(build_directory, census=LUMILANG, split=False):
    """{part: flash bytes} of one linked image, the parts that census holds; split gives that and {part: code bytes} (CI-53 caps the code)."""
    build_directory = Path(build_directory).resolve()
    map_file = build_directory / "panel.map"
    if not map_file.is_file():
        raise Refused(f"{build_directory} has no panel.map: the image was not linked there")
    map_text = map_file.read_text(errors="replace")
    linked = {where: dict(sections) for where, sections in map_sections(map_text)[0].items() if LINKED_OBJECT.search(where)}
    if not linked:
        raise Refused(f"{map_file} links no LumiLang object ({LINKED_OBJECT.pattern}): not an image this tool can read")
    files = {where: sections for where, sections in linked.items() if census.reads(where)}
    nm = tool_of(build_directory, "CMAKE_NM")
    sources = {where: symbol_sources(build_directory, nm, path)
               for path, where in object_files(build_directory, files).items() if where}
    parts = census.holds(place(files, sources), linked)
    return (parts, census.holds(place(files, sources, code_only=True), linked)) if split else parts


def figures_of(target, parts):
    figures = {f"{target}/{part}": size for part, size in parts.items()}
    figures[f"{target}/{TOTAL}"] = sum(parts.values())
    return figures


def load_baseline(census):
    data = json.loads(census.baseline.read_text())
    return data["figures"], data.get("debug", {})


def write_baseline(census, figures, debug):
    """One entry per line, so two pull requests that move different parts merge without a conflict."""
    def block(entries):
        return ",\n".join(f"  {json.dumps(key)}: {json.dumps(entries[key])}" for key in sorted(entries))
    census.baseline.write_text('{\n "figures": {\n' + block(figures) + '\n },\n "debug": {\n' + block(debug) + "\n }\n}\n")


def compare(target, parts, baseline, debug_listed, census=LUMILANG):
    """(failures, warnings, rows) for one image: each part and the total against the baseline, each debug part listed.
    A saving, or a part no longer linked, only warns."""
    failures, warnings, rows = [], [], []
    measured = figures_of(target, parts)
    for key in sorted(measured, key=lambda name: (not name.endswith("/" + TOTAL), -measured[name])):
        value, part = measured[key], key.split("/", 1)[1]
        debug = value if part != TOTAL and DEBUG_PART.search(part) else 0
        if key not in baseline:
            failures.append(f"{key} {value} has no baseline: record it")
            rows.append((key, None, value, None, debug))
            continue
        base = baseline[key][0]
        rows.append((key, base, value, value - base, debug))
        if value > base + NOISE:
            failures.append(f"{key} grew {value - base:+} B to {value} and its baseline holds {base}: "
                            f"record it with its cause, or take the growth out")
        elif value < base - NOISE:
            warnings.append(f"{key} shrank {value - base:+} B to {value}: record the saving so it stays saved")
    warnings += [f"{key} is in the baseline and no longer linked: record it as 0, which removes it"
                 for key in gone_modules(target, baseline, parts)]
    warnings += [f"{key} is listed as debug and no longer linked: remove the entry"
                 for key in gone_modules(target, debug_listed, parts)]
    failures += [f"{target}/{part} links {size} B of debug code: build it out of the release image, or list it under "
                 f"\"debug\" in {census.baseline.name} with a reason" for part, size in sorted(parts.items())
                 if DEBUG_PART.search(part) and f"{target}/{part}" not in debug_listed]
    return failures, warnings, rows


def summary(rows, census=LUMILANG):
    out = [f"| image/{census.column} | baseline | measured | delta | debug |", "|---|---:|---:|---:|---:|"]
    for key, base, value, delta, debug in rows:
        change = "new" if delta is None else f"{delta:+}"
        out.append(f"| {key} | {'' if base is None else base} | {value} | {change} | {debug or ''} |")
    return "\n".join(out)


def report(census, rows, failures, warnings, moved):
    shown = [row for row in rows if row[0].endswith("/" + TOTAL) or row[3] is None or abs(row[3]) > NOISE or row[4]]
    publish(summary(rows, census), failures, moved,
            f"{census.name} flash against the baseline (CAP-9): totals, parts moved or debug",
            f"{census.tool}.py", summary(shown, census), warnings)


def command_measure(census, arguments):
    records = [row for directory in arguments.build_directories
               for row in sizerecords.part_records(sizerecords.chip_of(directory), census.name.lower(), measure(directory, census))]
    print(sizerecords.render(records, arguments.format))
    return 0


def command_check(census, arguments):
    baseline, debug_listed = load_baseline(census)
    failures, warnings, rows, moved = check_built(arguments.built, partial(measure, census=census),
                                                  partial(compare, census=census), baseline, debug_listed)
    failures += raises_unnamed(arguments, baseline, line_of, census.baseline.relative_to(ROOT).as_posix())
    report(census, rows, failures, warnings, moved)
    return 1 if failures else 0


def command_lower(census, arguments):
    baseline, debug_listed = load_baseline(census)
    for target, parts in measure_built(arguments.built, partial(measure, census=census)):
        baseline = lower_figures(target, compare(target, parts, baseline, debug_listed, census)[2], parts, baseline, LOWERED_WHY)
        for key in gone_modules(target, debug_listed, parts):
            del debug_listed[key]
    write_baseline(census, baseline, debug_listed)
    return 0


def command_record(census, arguments):
    check_why(arguments.why)
    figures, debug = load_baseline(census) if census.baseline.exists() else ({}, {})
    record_assignments(arguments, census.baseline, figures, line_of, "TARGET/PART")
    write_baseline(census, figures, debug)
    return 0


# The made-up image both censuses' selftests read: a map and the sources nm would give, with objects of each side, one
# of the firmware's in the engine's archive and a header's code inlined into it.
ENGINE, FONT, DUMP = ("esp-idf/lumilang/liblumilang.a(lumilang.c.obj)", "esp-idf/lumilang/liblumilang.a(hearth_body_17.c.obj)",
                      "esp-idf/lumilang/liblumilang.a(lumilang_dump.c.obj)")
REMOTE, PROBE, DOCUMENT = ("esp-idf/lumilang_remote/liblumilang_remote.a(lumilang_remote.c.obj)",
                           "esp-idf/lumilang_remote/liblumilang_remote.a(remote_debug.c.obj)",
                           "esp-idf/lumilang_remote/liblumilang_remote.a(demo.lumi.json.S.obj)")
GLUE, MERGE = "esp-idf/main/libmain.a(plug_doc.c.obj)", "esp-idf/lumilang/liblumilang.a(luminode_merge.c.obj)"
# what each census (firmware: True) must hold of it, and the part a raise and a debug listing are tried on
HELD = {False: {"lumilang_build.inc": 0x460, "lumilang.c": 0x200 + 0x4 + 0x10, "hearth_body_17.c": 0x800, "lumilang_dump.c": 0x300, "luminode.h": 0x30},
        True: {"lumilang_remote.c": 0x320, "remote_debug.c": 0x80, "plug_doc.c": 0x100, "luminode_merge.c": 0x200, "demo.lumi.json.S": 0x400}}
# ...and the code of it alone: the text and literal pools of each part, no string, constant, initialised data or embedded document
HELD_CODE = {False: {"lumilang_build.inc": 0x420, "lumilang.c": 0x200 + 0x10, "lumilang_dump.c": 0x300, "luminode.h": 0x30},
             True: {"lumilang_remote.c": 0x300, "remote_debug.c": 0x80, "plug_doc.c": 0x100, "luminode_merge.c": 0x200}}
TRIED = {False: ("lumilang_build.inc", "lumilang_dump.c"), True: ("lumilang_remote.c", "remote_debug.c")}


def made_up_image(census, extra_bytes=0, code_only=False):
    """The parts that census holds of a tiny image placed from a made-up map: two parts of one engine object, a merged
    string section the map shows as 0x0, a symbol with no line, bss, a font and the dump; the plugin, glue, merge (in
    the engine's archive, with a header's code inlined), embedded document and debug probe of the firmware.
    extra_bytes grow the part it tries a raise on."""
    entries = [(".flash.text", ".text.build_self", 0x400 + (0 if census.firmware else extra_bytes), ENGINE),
               (".flash.text", ".literal.build_self", 0x20, ENGINE),
               (".flash.text", ".text.render_tree", 0x200, ENGINE), (".flash.text", ".text.no_line", 0x10, ENGINE),
               (".dram0.bss", ".bss.state", 0x80, ENGINE), (".dram0.data", ".data.counter", 0x4, ENGINE),
               (".flash.rodata", ".rodata.hearth_body_17_glyph_bitmap", 0x800, FONT), (".flash.text", ".text.dump_node", 0x300, DUMP),
               (".flash.text", ".text.fetch_image", 0x300 + (extra_bytes if census.firmware else 0), REMOTE),
               (".dram0.bss", ".bss.link", 0x40, REMOTE), (".flash.text", ".text.probe_hook", 0x80, PROBE),
               (".flash.text", ".text.doc_feed", 0x100, GLUE), (".flash.text", ".text.merge_tree", 0x200, MERGE),
               (".flash.text", ".text.tree_count", 0x30, MERGE), (".flash.rodata", ".rodata.embedded", 0x400, DOCUMENT)]
    map_text = "Linker script and memory map\n\n" + "".join(
        f"{output}     0x42000000   {size:#x}\n {section}\n                0x42000000   {size:#x} {where}\n"
        for output, section, size, where in entries)
    for function, size, where in (("build_self", 0x40, ENGINE), ("fetch_image", 0x20, REMOTE)):
        map_text += (f".flash.rodata   0x3c000000   {size:#x}\n .rodata.{function}.str1.1\n                0x3c000000        0x0 {where}\n"
                     f"                                 {size:#x} (size before relaxing)\n")
    files = {where: dict(sections) for where, sections in map_sections(map_text)[0].items()}
    sources = {ENGINE: {"build_self": "lumilang_build.inc", "render_tree": "lumilang.c", "counter": "lumilang.c"},
               FONT: {"hearth_body_17_glyph_bitmap": "hearth_body_17.c"}, DUMP: {"dump_node": "lumilang_dump.c"},
               REMOTE: {"fetch_image": "lumilang_remote.c"}, PROBE: {"probe_hook": "remote_debug.c"}, GLUE: {"doc_feed": "plug_doc.c"},
               MERGE: {"merge_tree": "luminode_merge.c", "tree_count": "luminode.h"}}
    return census.holds(place({where: sections for where, sections in files.items() if census.reads(where)}, sources, code_only=code_only), files)


def classification_cases(census):
    """The cases of the split: what the census holds of the made-up image and what it leaves to the other."""
    parts, other = made_up_image(census), made_up_image(LUMILANG if census.firmware else FIRMWARE)
    grow = TRIED[census.firmware][0]
    return [
        ("every flash byte of this census's objects falls in one part, bss in none, and the other side's in no part of it",
         parts != HELD[census.firmware], False),
        ("a merged string counts at its size before merging, in its function's file", parts[grow] != HELD[census.firmware][grow], False),
        ("the two censuses hold no part in common and together every flash byte once, a firmware object in the engine's "
         "archive and a header's code inside it included",
         set(parts) & set(other) or sum(parts.values()) + sum(other.values()) != sum(sum(held.values()) for held in HELD.values()), False),
        ("the code of a part is its executable sections alone: a string, a constant table, initialised data and an embedded document are flash, not code",
         made_up_image(census, code_only=True) != HELD_CODE[census.firmware], False),
    ]


def ratchet_cases(census, target, baseline):
    """The cases of the rules on a part and the total, tried on that census's grow and debug parts."""
    grow, debug = TRIED[census.firmware]
    parts = made_up_image(census)
    listed = {f"{target}/{debug}": "LAB-13: selftest"}
    build_key, total_key = f"{target}/{grow}", f"{target}/{TOTAL}"
    saved = {**baseline, build_key: [baseline[build_key][0] + 4096, "CAP-9: selftest"]}
    recorded = {**baseline, build_key: [baseline[build_key][0] + 200, "CAP-9: selftest"], total_key: [baseline[total_key][0] + 200, "CAP-9: selftest"]}
    with_gone = {**saved, f"{target}/gone.c": [768, "CAP-9: selftest"]}

    def checked(extra, base=baseline, debug_listed=listed):
        return compare(target, made_up_image(census, extra), base, debug_listed, census)

    lowered = lower_figures(target, compare(target, parts, with_gone, listed, census)[2], parts, with_gone, LOWERED_WHY)
    grown = made_up_image(census, 1024)
    lowered_after_growth = lower_figures(target, compare(target, grown, baseline, listed, census)[2], grown, baseline, LOWERED_WHY)
    stale_listing = compare(target, parts, baseline, {**listed, f"{target}/lumilang_probe.c": "x"}, census)
    return [
        ("unchanged passes", checked(0)[0], False),
        ("1 B more in one part that is not recorded fails, naming it",
         [failure for failure in checked(1)[0] if failure.startswith(f"{build_key} grew +1 B")], True),
        ("200 B more that is not recorded fails, in the total too",
         [failure for failure in checked(200)[0] if failure.startswith(f"{total_key} grew +200 B")], True),
        ("growth that is not recorded does not warn", checked(200)[1], False),
        ("growth that is recorded in the part and the total passes", checked(200, recorded)[0], False),
        ("1 KB more in one part fails", checked(1024)[0], True),
        ("a part with no baseline fails", checked(0, {key: baseline[key] for key in baseline if key != build_key})[0], True),
        ("a saving does not fail", checked(0, saved)[0], False),
        ("a saving warns", not checked(0, saved)[1], False),
        ("a saving next to growth still fails", checked(1024, saved)[0], True),
        ("a part no longer linked warns", not checked(0, {**baseline, f"{target}/gone.c": [9, "x"]})[1], False),
        ("lowering leaves no saving to warn of", compare(target, parts, lowered, listed, census)[1], False),
        ("lowering never raises a figure", [key for key in lowered_after_growth
                                            if lowered_after_growth[key][0] > baseline[key][0]], False),
        ("lowering drops a part no longer linked", [key for key in lowered if key.endswith("/gone.c")], False),
        ("a debug part not listed fails", checked(0, baseline, {})[0], True),
        ("a debug listing for a part not linked warns and does not fail", stale_listing[0] or not stale_listing[1], False),
    ]


def command_selftest(census, _arguments):
    target = "esp32c3-4mb"
    baseline = {key: [value, "CAP-9: selftest"] for key, value in figures_of(target, made_up_image(census)).items()}
    total_key = f"{target}/{TOTAL}"
    return selftest_result(classification_cases(census) + ratchet_cases(census, target, baseline)
                           + record_cases(total_key, baseline[total_key][0], line_of))


def main(census=LUMILANG, argv=None, description=__doc__):
    parser = argparse.ArgumentParser(description=description, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = budget_commands(parser, partial(command_check, census), partial(command_record, census),
                               partial(command_lower, census), partial(command_selftest, census), "TARGET/PART=BYTES")
    measure_parser = commands.add_parser("measure", help=f"{census.name} flash per part of linked images")
    measure_parser.add_argument("build_directories", nargs="+")
    sizerecords.add_format(measure_parser)
    measure_parser.set_defaults(run=partial(command_measure, census))
    return run_command(parser, argv, census.tool)


if __name__ == "__main__":
    sys.exit(main())
