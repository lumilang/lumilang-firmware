#!/usr/bin/env python3
"""lumilangcensus - the LumiLang flash each shipped image links, per part, held to a baseline that only rises with a named reason.

    lumilangcensus.py measure BUILD_DIR... [--json]  LumiLang flash per part, and the debug parts among them
    lumilangcensus.py check --built FILE [--base REV --pull N | --body FILE]
                                                  hold the images CI built to benchmarks/lumilang-usage.json
    lumilangcensus.py record --why "ID: reason" TARGET/PART=BYTES...
                                                  write figures into the baseline (a raise, a saving, a new part;
                                                  0 removes a part no longer linked)
    lumilangcensus.py lower --built FILE             write only the savings into the baseline, never a raise
    lumilangcensus.py selftest                       break each rule on a made-up image and expect a refusal

LumiLang is every linked object of liblumilang.a and liblumilang_remote.a (with its embedded documents), and main's plug_view.c and plug_doc.c.
Flash is their code, read-only data and initialised data from panel.map, plus each string literal section at its
size before the linker merges it (the map charges the merged pool to the first object, so a LumiLang string shows 0x0).
A part is the source file a symbol is defined in by DWARF (nm -l), so a `.inc` of lumilang/engine/CLAUDE.md's layer table
is its own part; a symbol with no line is charged to its object file. Every byte lands in exactly one part. A part
or the total past its baseline by more than 256 B fails and needs a `Budget:` line as imagebudget's does; one under it,
or no longer linked, only warns, and the scheduled run on main lowers it (`lower`). A debug part (the tree dump, LAB-13)
linked in an image is listed under "debug" in the baseline with its reason, or the check fails. @req CAP-9
"""
import argparse
import collections
import json
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from imagebudget import Refused, budget_commands, run_command, selftest_result  # noqa: E402
from imagebudget import REGISTER_ID, publish, raised_without_reason, raises_unnamed, register_ids  # noqa: E402
# the shared check and lowering apply lvglcensus's TOLERANCE, so this census takes the same one
from lvglcensus import (TOLERANCE, check_built, gone_modules, lower_figures, map_sections, measure_built,  # noqa: E402
                        object_files, tool_of)

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "benchmarks" / "lumilang-usage.json"
TOTAL = "total"
LOWERED_WHY = "CAP-9: lowered to what the image links, by the scheduled run"
LUMILANG_FILE = re.compile(r"liblumilang\.a\(|liblumilang_remote\.a\(|plug_(view|doc)\.c\.obj\)$")
DEBUG_PART = re.compile(r"dump|debug")
STRING_SECTION = re.compile(r"^\.s?rodata(?:\.(.+?))?\.str\d+\.\d+$")
SECTION_PREFIX = re.compile(r"^\.(?:text|literal|iram1|iram0\.text|s?rodata|s?data|s?bss|flash\.\w+)\.(?:(?:unlikely|hot|startup)\.)?")
CLONE_SUFFIX = re.compile(r"(?:\.(?:part|isra|constprop)\.\d+|\.cold)+$")
# the map prints a merged string section as 0x0 and its size before merging on the line after the file
PREMERGE = re.compile(r"^ (\.s?rodata\S*\.str\d+\.\d+)\s*\n\s+0x[0-9a-f]+\s+0x0 (\S.*)\n\s+0x([0-9a-f]+) \(size before relaxing\)", re.M)


def unit_of(where):
    """The object file a map name stands for, without its .obj: the part of a symbol DWARF gives no line."""
    return re.sub(r".*[/(]", "", where).rstrip(")").removesuffix(".obj")


def add_premerge_strings(map_text, files):
    """Each LumiLang string section at its pre-merge size, into files {map name: {section: (bytes, flash)}}."""
    for found in PREMERGE.finditer(map_text):
        where = found.group(2).strip()
        if where in files:
            files[where][found.group(1)] = (int(found.group(3), 16), True)


def symbol_name(section):
    """The symbol a -ffunction-sections / -fdata-sections section holds, as nm names it (clones keep their suffix)."""
    strings = STRING_SECTION.match(section)
    return (strings.group(1) or "") if strings else SECTION_PREFIX.sub("", section)


def place(files, sources):
    """{part: flash bytes} of files {map name: {section: (bytes, flash)}} given sources {map name: {symbol: file}}.
    Initialised data is stored in flash; bss and other RAM-only sections are not LumiLang flash."""
    parts = collections.Counter()
    for where, sections in files.items():
        for section, (size, flash) in sections.items():
            if flash or section.startswith((".data", ".sdata")):
                symbol = symbol_name(section)
                found = sources.get(where, {})
                parts[found.get(symbol) or found.get(CLONE_SUFFIX.sub("", symbol)) or unit_of(where)] += size
    return dict(parts)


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


def measure(build_directory):
    """{part: flash bytes} of one linked image."""
    build_directory = Path(build_directory).resolve()
    map_file = build_directory / "panel.map"
    if not map_file.is_file():
        raise Refused(f"{build_directory} has no panel.map: the image was not linked there")
    map_text = map_file.read_text(errors="replace")
    files = {where: dict(sections) for where, sections in map_sections(map_text)[0].items() if LUMILANG_FILE.search(where)}
    if not files:
        raise Refused(f"{map_file} links no LumiLang object ({LUMILANG_FILE.pattern}): not an image this tool can read")
    add_premerge_strings(map_text, files)
    nm = tool_of(build_directory, "CMAKE_NM")
    sources = {where: symbol_sources(build_directory, nm, path)
               for path, where in object_files(build_directory, files).items() if where}
    return place(files, sources)


def figures_of(target, parts):
    figures = {f"{target}/{part}": size for part, size in parts.items()}
    figures[f"{target}/{TOTAL}"] = sum(parts.values())
    return figures


def load_baseline(text=None):
    data = json.loads(BASELINE.read_text() if text is None else text)
    return data["figures"], data.get("debug", {})


def write_baseline(figures, debug):
    """One entry per line, so two pull requests that move different parts merge without a conflict."""
    def block(entries):
        return ",\n".join(f"  {json.dumps(key)}: {json.dumps(entries[key])}" for key in sorted(entries))
    BASELINE.write_text('{\n "figures": {\n' + block(figures) + '\n },\n "debug": {\n' + block(debug) + "\n }\n}\n")


def compare(target, parts, baseline, debug_listed):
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
        if value > base + TOLERANCE:
            failures.append(f"{key} grew {value - base:+} B to {value} (tolerance {TOLERANCE}): "
                            f"raise it with a reason, or take the growth out")
        elif value < base - TOLERANCE:
            warnings.append(f"{key} shrank {value - base:+} B to {value}: record the saving so it stays saved")
    warnings += [f"{key} is in the baseline and no longer linked: record it as 0, which removes it"
                 for key in gone_modules(target, baseline, parts)]
    warnings += [f"{key} is listed as debug and no longer linked: remove the entry"
                 for key in gone_modules(target, debug_listed, parts)]
    failures += [f"{target}/{part} links {size} B of debug code: build it out of the release image, or list it under "
                 f"\"debug\" in {BASELINE.name} with a reason" for part, size in sorted(parts.items())
                 if DEBUG_PART.search(part) and f"{target}/{part}" not in debug_listed]
    return failures, warnings, rows


def summary(rows):
    out = ["| image/part | baseline | measured | delta | debug |", "|---|---:|---:|---:|---:|"]
    for key, base, value, delta, debug in rows:
        change = "new" if delta is None else f"{delta:+}"
        out.append(f"| {key} | {'' if base is None else base} | {value} | {change} | {debug or ''} |")
    return "\n".join(out)


def report(rows, failures, warnings, moved):
    shown = [row for row in rows if row[0].endswith("/" + TOTAL) or row[3] is None or abs(row[3]) > TOLERANCE or row[4]]
    publish(summary(rows), failures, moved, "LumiLang flash against the baseline (CAP-9): totals, parts moved or debug",
            "lumilangcensus.py", summary(shown), warnings)


def command_measure(arguments):
    for directory in arguments.build_directories:
        parts = measure(directory)
        if arguments.json:
            print(json.dumps({"build": directory, "parts": parts}))
            continue
        print(f"{directory}: LumiLang flash {sum(parts.values())} B in {len(parts)} parts")
        for part, size in sorted(parts.items(), key=lambda item: -item[1]):
            print(f"  {part:34} {size:7}{'  debug' if DEBUG_PART.search(part) else ''}")
    return 0


def command_check(arguments):
    baseline, debug_listed = load_baseline()
    failures, warnings, rows, moved = check_built(arguments.built, measure, compare, baseline, debug_listed)
    failures += raises_unnamed(arguments, baseline, BASELINE.relative_to(ROOT).as_posix())
    report(rows, failures, warnings, moved)
    return 1 if failures else 0


def command_lower(arguments):
    baseline, debug_listed = load_baseline()
    for target, parts in measure_built(arguments.built, measure):
        baseline = lower_figures(target, compare(target, parts, baseline, debug_listed)[2], parts, baseline, LOWERED_WHY)
        for key in gone_modules(target, debug_listed, parts):
            del debug_listed[key]
    write_baseline(baseline, debug_listed)
    return 0


def record_figure(figures, key, value, why):
    """figures[key] = [value, why]; 0 removes it. A raise prints the `Budget:` line the pull request body needs."""
    before = figures.pop(key, [None])[0]
    if value:
        figures[key] = [value, why]
    if before is not None and value > before:
        print(f"Budget: {key} {value - before:+} B {why}")


def command_record(arguments):
    if not any(found in register_ids() for found in REGISTER_ID.findall(arguments.why)):
        raise Refused(f"--why must name a register id that requirements.yml holds: {arguments.why!r}")
    figures, debug = load_baseline() if BASELINE.exists() else ({}, {})
    for assignment in arguments.figures:
        key, _, value = assignment.partition("=")
        if "/" not in key or not value.isdigit():
            raise Refused(f"{assignment}: not TARGET/PART=BYTES")
        record_figure(figures, key, int(value), arguments.why)
    write_baseline(figures, debug)
    return 0


def made_up_image(extra_bytes=0, dump_bytes=0x300):
    """The parts of a tiny image placed from a made-up map and the sources nm would give: two parts of one engine
    object, a merged string section the map shows as 0x0, a symbol with no line, bss, a font and the dump."""
    engine, font, dump = ("esp-idf/lumilang/liblumilang.a(lumilang.c.obj)", "esp-idf/lumilang/liblumilang.a(hearth_body_17.c.obj)",
                          "esp-idf/lumilang/liblumilang.a(lumilang_dump.c.obj)")
    entries = [(".flash.text", ".text.build_self", 0x400 + extra_bytes, engine), (".flash.text", ".text.render_tree", 0x200, engine),
               (".flash.text", ".text.no_line", 0x10, engine), (".dram0.bss", ".bss.state", 0x80, engine),
               (".dram0.data", ".data.counter", 0x4, engine), (".flash.rodata", ".rodata.hearth_body_17_glyph_bitmap", 0x800, font),
               (".flash.text", ".text.dump_node", dump_bytes, dump)]
    map_text = "Linker script and memory map\n\n" + "".join(
        f"{output}     0x42000000   {size:#x}\n {section}\n                0x42000000   {size:#x} {where}\n"
        for output, section, size, where in entries)
    map_text += (f".flash.rodata   0x3c000000   0x40\n .rodata.build_self.str1.1\n                0x3c000000        0x0 {engine}\n"
                 "                                 0x40 (size before relaxing)\n")
    files = {where: dict(sections) for where, sections in map_sections(map_text)[0].items()}
    add_premerge_strings(map_text, files)
    sources = {engine: {"build_self": "lumilang_build.inc", "render_tree": "lumilang.c", "counter": "lumilang.c"},
               font: {"hearth_body_17_glyph_bitmap": "hearth_body_17.c"}, dump: {"dump_node": "lumilang_dump.c"}}
    return place(files, sources)


def command_selftest(_arguments):
    target = "esp32c3-4mb"
    parts = made_up_image()
    baseline = {key: [value, "CAP-9: selftest"] for key, value in figures_of(target, parts).items()}
    listed = {f"{target}/lumilang_dump.c": "LAB-13: selftest"}
    build_key = f"{target}/lumilang_build.inc"
    saved = {**baseline, build_key: [baseline[build_key][0] + 4096, "CAP-9: selftest"]}
    raised = {**baseline, f"{target}/{TOTAL}": [baseline[f"{target}/{TOTAL}"][0] + 4096, "CAP-9: a new screen"]}
    with_gone = {**saved, f"{target}/gone.c": [768, "CAP-9: selftest"]}
    lowered = lower_figures(target, compare(target, parts, with_gone, listed)[2], parts, with_gone, LOWERED_WHY)
    grown = made_up_image(1024)
    lowered_after_growth = lower_figures(target, compare(target, grown, baseline, listed)[2], grown, baseline, LOWERED_WHY)
    stale_listing = compare(target, parts, baseline, {**listed, f"{target}/lumilang_probe.c": "x"})
    cases = [
        ("every byte falls in one part", sum(parts.values()) != 0x400 + 0x200 + 0x10 + 0x4 + 0x800 + 0x300 + 0x40, False),
        ("a merged string counts at its size before merging, in its function's file", parts["lumilang_build.inc"] != 0x440, False),
        ("a symbol DWARF gives no line is charged to its object", parts["lumilang.c"] != 0x200 + 0x4 + 0x10, False),
        ("bss is not flash", "state" in parts, False),
        ("unchanged passes", compare(target, parts, baseline, listed)[0], False),
        ("growth within tolerance passes", compare(target, made_up_image(200), baseline, listed)[0], False),
        ("growth within tolerance does not warn", compare(target, made_up_image(200), baseline, listed)[1], False),
        ("1 KB more in one part fails", compare(target, made_up_image(1024), baseline, listed)[0], True),
        ("a part with no baseline fails", compare(target, parts, {key: baseline[key] for key in baseline if key != build_key}, listed)[0], True),
        ("a saving does not fail", compare(target, parts, saved, listed)[0], False),
        ("a saving warns", not compare(target, parts, saved, listed)[1], False),
        ("a saving next to growth still fails", compare(target, made_up_image(1024), saved, listed)[0], True),
        ("a part no longer linked warns", not compare(target, parts, {**baseline, f"{target}/gone.c": [9, "x"]}, listed)[1], False),
        ("lowering leaves no saving to warn of", compare(target, parts, lowered, listed)[1], False),
        ("lowering never raises a figure", [key for key in lowered_after_growth
                                            if lowered_after_growth[key][0] > baseline[key][0]], False),
        ("lowering drops a part no longer linked", [key for key in lowered if key.endswith("/gone.c")], False),
        ("a debug part not listed fails", compare(target, parts, baseline, {})[0], True),
        ("a debug listing for a part not linked warns and does not fail", stale_listing[0] or not stale_listing[1], False),
        ("a raise without a body line fails", raised_without_reason(raised, baseline, ""), True),
        ("a raise named in the body passes",
         raised_without_reason(raised, baseline, f"Budget: {target}/{TOTAL} +4096 B CAP-9 a new screen"), False),
    ]
    return selftest_result(cases)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = budget_commands(parser, command_check, command_record, command_lower, command_selftest, "TARGET/PART=BYTES")
    measure_parser = commands.add_parser("measure", help="LumiLang flash per part of linked images")
    measure_parser.add_argument("build_directories", nargs="+")
    measure_parser.add_argument("--json", action="store_true", help="one JSON line per image")
    measure_parser.set_defaults(run=command_measure)
    return run_command(parser, argv, "lumilangcensus")


if __name__ == "__main__":
    sys.exit(main())
