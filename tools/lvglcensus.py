#!/usr/bin/env python3
"""lvglcensus - the LVGL each shipped image links, per module, held to a baseline that every change to it records.

    lvglcensus.py measure BUILD_DIR... [--json]   LVGL flash per module, what of it a caller outside LVGL reaches,
                                                  and the switch that drops each dead module
    lvglcensus.py check --built FILE [--base REV --pull N | --body FILE]
                                                  hold the images CI built to benchmarks/lvgl-usage.json
    lvglcensus.py record --why "ID: cause" | unknown [--at SHA] TARGET/MODULE=BYTES...
                                                  write figures into the baseline (a raise, a saving, a new module;
                                                  0 removes a module no longer linked)
    lvglcensus.py lower --built FILE              write only the savings into the baseline, never a raise
    lvglcensus.py selftest                        break each rule on a made-up image and expect a refusal

Flash is the code and read-only data of liblvgl__lvgl.a's input sections in panel.map, so every linked LVGL byte falls
in one module; a merged string or constant section counts at its own size before the linker merges it, since the map
charges the whole pool to its first member, whichever object that is. A section is used when a linked section outside
LVGL reaches it through relocations (objdump -t -r); a reference from LVGL code into another module's class descriptor
(the default theme's type checks) is not followed, since comparing a pointer needs nothing behind it. The rest is dead:
the baseline's "dead" names each module holding any with a reason per image, or the check fails. A module the baseline's
"refused" names (a widget or monitor the panel replaced) fails any image that links a byte of it. A module or the total
past its baseline by any byte fails (two builds of one tree link the same LVGL), so a change records what it adds with
`record`, which writes its cause, the change, the main commit and the date as imagebudget's does; one under it, or no
longer linked, only warns, and the scheduled run on main lowers it (`lower`). A raise past 256 B needs a `Budget:` line
as imagebudget's does.
@req CAP-8
"""
import argparse
import collections
import concurrent.futures
import functools
import json
import os
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sizerecords  # noqa: E402
from imagebudget import (Refused, attributed, budget_commands, built_targets, check_why, measured_at,  # noqa: E402
                         publish, raises_unnamed, record_assignments, record_cases, run_command, selftest_result)

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "benchmarks" / "lvgl-usage.json"
SETS = ROOT / "panel" / "sets"
LVGL_ARCHIVE = "liblvgl__lvgl.a"
LVGL_OBJECTS = "__idf_lvgl__lvgl.dir"
TOLERANCE = 256   # the per-PR line: a raise past it needs a `Budget:` line
NOISE = 0         # two builds of one tree link the same bytes (the same figures on four runs of commits that change no firmware)
TOTAL = "total"
LOWERED_WHY = "CAP-8: lowered to what the image links, by the scheduled run"
NOT_ALLOCATED = re.compile(r"^\.(debug|comment|note|riscv\.attributes|xtensa\.info|xt\.|stab)")
CLASS_DESCRIPTOR = re.compile(r"^lv_\w+_class$")
INPUT_SECTION = re.compile(r"^ (\S+)\s+0x[0-9a-f]+\s+0x([0-9a-f]+)\s+(\S.*)$")
INPUT_NAME_ONLY = re.compile(r"^ (\S+)\s*$")
INPUT_CONTINUED = re.compile(r"^\s+0x[0-9a-f]+\s+0x([0-9a-f]+)\s+(\S.*)$")
OUTPUT_SECTION = re.compile(r"^(\.\S+)")
# a merged string or constant section: the map shows the whole pool on its first member and 0x0 on the rest
MERGED = re.compile(r"\.(?:str\d+\.\d+|cst\d+)$")
PREMERGE_SIZE = re.compile(r"^\s+0x([0-9a-f]+) \(size before relaxing\)$")
SYMBOL_LINE = re.compile(r"^[0-9a-f]+\s(.{7})\s(\S+)\s+[0-9a-f]+\s+(.*)$")
# (source path under LVGL, module, the Kconfig switch that drops it or None); first match wins; {name} and {upper}
# are the pattern's group
MODULES = [
    (r"font/lv_font_montserrat_(\d+)", "font-montserrat-{name}", "CONFIG_LV_FONT_MONTSERRAT_{upper}"),
    (r"font/", "font-engine", None),
    (r"misc/lv_text|misc/lv_bidi", "text-layout", None),
    (r"draw/lv_draw_label", "draw-label", None),
    (r"draw/sw/lv_draw_sw_letter", "draw-software-glyph", None),
    (r"draw/sw/blend/", "draw-software-blend", None),
    (r"draw/sw/lv_draw_sw_(fill|grad)", "draw-software-fill", None),
    (r"draw/sw/lv_draw_sw_border", "draw-software-border", None),
    (r"draw/sw/lv_draw_sw_box_shadow", "draw-software-shadow", "CONFIG_LV_DRAW_SW_COMPLEX"),
    (r"draw/sw/lv_draw_sw_mask", "draw-software-mask", "CONFIG_LV_DRAW_SW_COMPLEX"),
    (r"draw/sw/lv_draw_sw_arc", "draw-software-arc", None),
    (r"draw/sw/lv_draw_sw_(img|transform)", "draw-software-image", None),
    (r"draw/sw/lv_draw_sw_line", "draw-software-line", None),
    (r"draw/sw/lv_draw_sw_triangle", "draw-software-triangle", None),
    (r"draw/sw/", "draw-software-dispatch", None),
    (r"src/image/|draw/lv_image_decoder|libs/", "image-decoder", None),
    (r"draw/lv_draw_(rect|arc|line|triangle|image|mask|vector|blur|3d)", "draw-front", None),
    (r"draw/", "draw-core", None),
    (r"widgets/(\w+)/", "widget-{name}", "CONFIG_LV_USE_{upper}"),
    (r"src/fs/|misc/lv_fs", "file-system", None),
    (r"debugging/sysmon|others/sysmon", "sysmon", "CONFIG_LV_USE_SYSMON"),
    (r"core/lv_observer|others/observer", "observer", "CONFIG_LV_USE_OBSERVER"),
    (r"core/lv_obj_style|misc/lv_style", "style", None),
    (r"core/lv_obj_scroll", "scroll", None),
    (r"core/lv_refr", "refresh", None),
    (r"core/lv_group", "focus-group", None),
    (r"core/lv_obj_event|misc/lv_event", "event", None),
    (r"core/", "object-tree", None),
    (r"layouts/flex", "layout-flex", "CONFIG_LV_USE_FLEX"),
    (r"layouts/grid", "layout-grid", "CONFIG_LV_USE_GRID"),
    (r"layouts/", "layout-core", None),
    (r"indev/lv_indev_gesture", "gesture", "CONFIG_LV_USE_GESTURE_RECOGNITION"),
    (r"indev/", "input", None),
    (r"display/", "display", None),
    (r"misc/lv_anim", "animation", None),
    (r"misc/lv_timer|tick/|osal/", "timer", None),
    (r"misc/cache", "cache", None),
    (r"misc/lv_(area|math|color|matrix|palette)", "math", None),
    (r"misc/lv_(ll|array|rb|iter|circle_buf|tree)", "container", None),
    (r"misc/", "misc", None),
    (r"stdlib/", "stdlib", None),
    (r"themes/default", "theme-default", "CONFIG_LV_USE_THEME_DEFAULT"),
    (r"themes/", "theme", None),
    (r"lv_init", "init", None),
    (r"main/lvhook/", "panel-hook", None),
]


def line_of(_key):
    """The per-PR line of a figure: the same for every module, part and total."""
    return TOLERANCE


def module_of(source):
    """(module, switch) of an LVGL source path relative to the library, or of a bare object name."""
    for pattern, module, switch in MODULES:
        found = re.search(pattern, source)
        if found:
            group = (found.group(1) if found.groups() else None) or ""
            return (module.format(name=group.replace("_", "-")),
                    switch and switch.format(upper=group.upper()))
    return "other", None


def is_flash(output_section, input_section):
    """Code and read-only data, wherever the linker placed them; initialised data and bss are not flash here."""
    if "text" in output_section or input_section.startswith((".text", ".literal", ".iram")):
        return True
    return "rodata" in input_section or output_section == ".flash.rodata"


def map_sections(map_text):
    """{file: {input section: (bytes, flash)}} of every linked allocated input section, a merged one at its own size
    before merging, and the cross reference table as {symbol: (defining file, [referring files])}, empty if the image
    was linked without --cref."""
    linked = collections.defaultdict(dict)
    start = map_text.find("Linker script and memory map")
    if start < 0:
        raise Refused("not a GNU ld map: no 'Linker script and memory map'")
    cross_start = map_text.find("Cross Reference Table", start)
    memory_map = map_text[start:cross_start if cross_start >= 0 else len(map_text)]
    output, pending = "", None
    lines = memory_map.split("\n") + [""]
    for index, line in enumerate(lines):
        heading = OUTPUT_SECTION.match(line)
        if heading:
            output, pending = heading.group(1), None
            continue
        found = INPUT_SECTION.match(line)
        if found:
            section, size, where = found.group(1), int(found.group(2), 16), found.group(3).strip()
        elif pending and INPUT_CONTINUED.match(line):
            found = INPUT_CONTINUED.match(line)
            section, size, where = pending, int(found.group(1), 16), found.group(2).strip()
        else:
            named = INPUT_NAME_ONLY.match(line)
            pending = named.group(1) if named and not line.startswith("  ") else None
            continue
        pending = None
        size = own_size(section, size, lines[index + 1])
        if size and not NOT_ALLOCATED.match(section) and section != "*fill*":
            linked[where][section] = (size, is_flash(output, section))
    return linked, cross_references(map_text[cross_start:]) if cross_start >= 0 else {}


def own_size(section, size, following):
    """An input section's bytes: a merged one's from the map's next line, its size before the linker merged it."""
    premerge = PREMERGE_SIZE.match(following) if MERGED.search(section) else None
    return int(premerge.group(1), 16) if premerge else size


def cross_references(table):
    """{symbol: (defining file, [referring files])} of ld's cross reference table; a long name sits alone on its
    line with the defining file on the next."""
    references, symbol = {}, None
    for line in table.split("\n")[3:]:
        if not line.strip():
            continue
        if not line.startswith(" "):
            parts = line.split()
            symbol = parts[0]
            references[symbol] = (parts[1] if len(parts) > 1 else None, [])
        elif symbol and references[symbol][0] is None:
            references[symbol] = (line.strip(), [])
        elif symbol:
            references[symbol][1].append(line.strip())
    return references


def is_lvgl(where):
    return f"{LVGL_ARCHIVE}(" in where


def member_name(where):
    found = re.search(r"\(([^()]+)\)$", where)
    return found.group(1) if found else os.path.basename(where)


def object_files(build_directory, files):
    """{object path: file as the map names it} for archive members ESP-IDF left under CMakeFiles/__idf_<lib>.dir, or
    the archive itself (None) for a member with no object there. A patched LVGL file compiles from a copy, so an older
    patch set's object can sit beside the linked one: of several, the one whose bytes the archive holds is taken."""
    paths, by_archive = {}, collections.defaultdict(set)
    for where in files:
        found = re.match(r"^(.*?)([^/]+)\.a\(([^()]+)\)$", where)
        if found:
            by_archive[(found.group(1), found.group(2)[len("lib"):])].add(found.group(3))
        else:
            paths[where] = where
    for (directory, library), members in by_archive.items():
        archive = f"{directory}lib{library}.a"
        objects = collections.defaultdict(list)
        for path in (Path(build_directory) / directory / "CMakeFiles" / f"__idf_{library}.dir").rglob("*.obj"):
            if path.name in members:
                objects[path.name].append(path)
        for member in members:
            found = objects[member]
            if len(found) > 1:
                found = [path for path in found if path.read_bytes() == archive_member(build_directory, archive, member)]
            if len(found) > 1 or (not found and objects[member]):
                raise Refused(f"{archive}({member}): {len(objects[member])} objects in the build tree and not one "
                              "the archive holds: a stale build tree, rebuild it")
            paths[str(found[0]) if found else archive] = f"{archive}({member})" if found else None
    return paths


def archive_member(build_directory, archive, member):
    """The bytes of member as the archive holds them."""
    shown = subprocess.run([tool_of(build_directory, "CMAKE_AR"), "p", archive, member], cwd=build_directory,
                           capture_output=True)
    if shown.returncode:
        raise Refused(f"ar p {archive} {member} failed: {shown.stderr.decode(errors='replace').strip()[:300]}")
    return shown.stdout


def symbol_tables(build_directory, paths, dump_tool, wanted):
    """{file as the map names it: (symbols {name: (section, global)}, sections' relocations {section: {symbol}})}."""
    shown = subprocess.run([dump_tool, "-t", "-r", *sorted(paths)], cwd=build_directory, capture_output=True, text=True)
    if shown.returncode:
        raise Refused(f"{dump_tool} -t -r failed: {shown.stderr.strip()[:300]}")
    return parse_symbol_dump(shown.stdout, wanted, paths)


def parse_symbol_dump(text, wanted, paths=None):
    """The symbol tables and relocations of the wanted objects in objdump -t -r output, keyed as the map names them
    (paths maps an object file to that name); other members are skipped."""
    tables = {}
    archive, current, mode, section = None, None, None, None
    for line in text.split("\n"):
        if line.startswith("In archive "):
            archive = line[len("In archive "):].rstrip(":")
            continue
        if "     file format " in line:
            where = member_key(line, archive, paths)
            current = tables.setdefault(where, ({}, collections.defaultdict(set))) if where in wanted else None
            mode = None
            continue
        if current is None:
            continue
        if line.startswith("SYMBOL TABLE"):
            mode = "symbols"
        elif line.startswith("RELOCATION RECORDS FOR ["):
            mode, section = "relocations", line[len("RELOCATION RECORDS FOR ["):].rstrip(":").rstrip("]")
        elif mode == "symbols":
            add_symbol(current[0], line)
        elif mode == "relocations":
            parts = line.split()
            if len(parts) >= 3 and parts[1].startswith("R_"):
                current[1][section].add(parts[2].split("+0x")[0].split("-0x")[0])
    return tables


def member_key(line, archive, paths):
    """The map's name for the object an objdump `<name>:     file format` line opens."""
    name = line.split(":     file format ")[0]
    return f"{archive}({name})" if archive and "(" not in name else (paths or {}).get(name) or name


def add_symbol(symbols, line):
    """One objdump -t line into {name: (section, global)}; undefined ones are skipped."""
    found = SYMBOL_LINE.match(line)
    if found:
        flags, defined_in, name = found.groups()
        if defined_in != "*UND*":
            symbols[name.split()[-1] if name.strip() else defined_in] = (defined_in, flags[0] == "g" or flags[1] == "w")


def section_graph(linked, tables):
    """LVGL nodes {(file, section): (bytes, flash)}, edges between them, and the roots: LVGL nodes a linked section
    outside LVGL refers to, with the referring file."""
    nodes = {(where, section): figure for where, sections in linked.items() if is_lvgl(where)
             for section, figure in sections.items()}
    defined = {}
    for where, (symbols, _) in tables.items():
        for name, (section, is_global) in symbols.items():
            if is_global and section in linked.get(where, {}):
                defined.setdefault(name, (where, section))
    edges, roots = collections.defaultdict(set), collections.defaultdict(set)
    for where, (symbols, relocations) in tables.items():
        sections = linked.get(where, {})
        anonymous = anonymous_sections(sections, symbols)
        for section, referenced in relocations.items():
            if section not in sections:
                continue
            for name in referenced:
                for target in targets_of(name, where, symbols, sections, defined, anonymous):
                    add_edge(where, section, target, nodes, edges, roots)
    return nodes, edges, roots


def targets_of(name, where, symbols, sections, defined, anonymous):
    """The linked sections a relocation against name in where points into: a section symbol, a local symbol, a
    global one, or for an assembler-local `.L` anchor each anonymous section of where."""
    if name in sections:
        return [(where, name)]
    if name in symbols and symbols[name][0] in sections and not symbols[name][1]:
        return [(where, symbols[name][0])]
    if name in defined:
        return [defined[name]]
    return [(where, unnamed) for unnamed in anonymous] if name.startswith(".L") else []


def anonymous_sections(sections, symbols):
    """Linked sections of one object that no named symbol lives in: where an assembler-local `.L` anchor points,
    which objdump names in a relocation and leaves out of the symbol table."""
    named = {section for name, (section, _) in symbols.items() if name != section}
    return [section for section in sections if section not in named]


def add_edge(where, section, target, nodes, edges, roots):
    if target not in nodes:
        return
    if is_lvgl(where):
        edges[(where, section)].add(target)
    else:
        roots[target].add(member_name(where))


def is_code(section):
    return section.startswith((".text", ".literal", ".iram"))


def class_sections(tables):
    """LVGL data sections that hold a widget or object class descriptor (lv_obj_has_class is code, not one)."""
    return {(where, section) for where, (symbols, _) in tables.items() if is_lvgl(where)
            for name, (section, _) in symbols.items() if CLASS_DESCRIPTOR.match(name) and not is_code(section)}


def reach(nodes, edges, roots, followed):
    seen, stack = set(roots), list(roots)
    while stack:
        source = stack.pop()
        for target in edges.get(source, ()):
            if target not in seen and followed(source, target):
                seen.add(target)
                stack.append(target)
    return seen


def census(linked, tables, sources):
    """Per module: flash, the code part of it (executable input sections: the rest is data), used and dead bytes, the switch, and for a dead module the LVGL sections that pull it in."""
    nodes, edges, roots = section_graph(linked, tables)
    module = {node: module_of(sources.get(member_name(node[0]), member_name(node[0]))) for node in nodes}
    classes = class_sections(tables)

    def followed(source, target):
        return not (target in classes and is_code(source[1]) and module[source][0] != module[target][0])

    used = reach(nodes, edges, set(roots), followed)
    modules = collections.defaultdict(lambda: {"flash": 0, "code": 0, "used": 0, "callers": set(), "pulled_by": set()})
    for node, (size, flash) in nodes.items():
        row = modules[module[node][0]]
        row["switch"] = module[node][1]
        if not flash:
            continue
        row["flash"] += size
        row["code"] += size if is_code(node[1]) else 0
        row["used"] += size if node in used else 0
        row["callers"] |= roots.get(node, set())
    for source, targets in edges.items():
        for target in targets:
            if target not in used and module[source][0] != module[target][0] and nodes[target][1]:
                modules[module[target][0]]["pulled_by"].add(f"{module[source][0]}:{source[1]}")
    result = {}
    for name, row in modules.items():
        if not row["flash"]:
            continue
        dead = row["flash"] - row["used"]
        result[name] = {"flash": row["flash"], "code": row["code"], "dead": dead, "switch": row["switch"],
                        "callers": sorted(row["callers"]), "pulled_by": sorted(row["pulled_by"]) if dead else []}
    return result


def lvgl_sources(paths):
    """{object member name: source path under LVGL} of the LVGL objects found in the build tree."""
    marker = f"/{LVGL_OBJECTS}/"
    sources = {member_name(where): path.split(marker, 1)[1][:-len(".obj")]
               for path, where in paths.items() if where and is_lvgl(where) and marker in path}
    return {member: source[source.rfind("src/"):] if "src/" in source else source for member, source in sources.items()}


def tool_of(build_directory, variable):
    """A binutils program of the toolchain this image was built with, as CMake recorded it."""
    cache = Path(build_directory) / "CMakeCache.txt"
    found = re.search(rf"^{variable}:FILEPATH=(.+)$", cache.read_text(errors="replace"), re.M) if cache.is_file() else None
    if not found or not Path(found.group(1)).is_file():
        raise Refused(f"{cache} names no {variable} that exists: the toolchain this image was built with is gone")
    return found.group(1)


def lvgl_callers(linked, references):
    """Linked files outside LVGL that refer to an LVGL symbol, from the cross reference table; every linked object
    when the image was linked without --cref."""
    if references:
        return {where for defining_file, referrers in references.values() if is_lvgl(defining_file)
                for where in referrers if not is_lvgl(where) and where in linked}
    return {where for where in linked if not is_lvgl(where) and ("(" in where or where.endswith(".obj"))}


def measure(build_directory):
    build_directory = Path(build_directory).resolve()
    map_file = build_directory / "panel.map"
    if not map_file.is_file():
        raise Refused(f"{build_directory} has no panel.map: the image was not linked there")
    linked, references = map_sections(map_file.read_text(errors="replace"))
    lvgl_files = {where for where in linked if is_lvgl(where)}
    if not lvgl_files:
        raise Refused(f"{map_file} links nothing from {LVGL_ARCHIVE}")
    wanted = lvgl_files | lvgl_callers(linked, references)
    paths = object_files(build_directory, wanted)
    sources = lvgl_sources(paths)
    if not sources:
        raise Refused(f"{build_directory} holds no {LVGL_OBJECTS}: without LVGL's objects no byte has a module")
    return census(linked, symbol_tables(build_directory, paths, tool_of(build_directory, "CMAKE_OBJDUMP"), wanted), sources)


def figures_of(target, modules):
    figures = {f"{target}/{name}": row["flash"] for name, row in modules.items()}
    figures[f"{target}/{TOTAL}"] = sum(row["flash"] for row in modules.values())
    return figures


def load_baseline(text=None):
    """(figures, dead, refused) of the baseline."""
    data = json.loads(BASELINE.read_text() if text is None else text)
    return data["figures"], data.get("dead", {}), data.get("refused", {})


def write_baseline(figures, dead, refused):
    """One entry per line, so two pull requests that move different modules merge without a conflict."""
    def block(name, entries):
        return f' "{name}": {{\n' + ",\n".join(f"  {json.dumps(key)}: {json.dumps(entries[key])}" for key in sorted(entries))
    BASELINE.write_text("{\n" + "\n },\n".join(block(name, entries) for name, entries in
                                                (("figures", figures), ("dead", dead), ("refused", refused))) + "\n }\n}\n")


def compare(target, modules, baseline, dead_listed, refused=None):
    """(failures, warnings, rows) for one image: each module and the total against the baseline, each dead
    module listed, and each refused module; a saving, or a module no longer linked, only warns."""
    failures, warnings, rows = [], [], []
    measured = figures_of(target, modules)
    for key in sorted(measured, key=lambda name: (not name.endswith("/" + TOTAL), -measured[name])):
        value, module = measured[key], key.split("/", 1)[1]
        dead = modules.get(module, {}).get("dead", 0)
        if key not in baseline:
            failures.append(f"{key} {value} has no baseline: record it")
            rows.append((key, None, value, None, dead))
            continue
        base = baseline[key][0]
        rows.append((key, base, value, value - base, dead))
        if value > base + NOISE:
            failures.append(f"{key} grew {value - base:+} B to {value} and its baseline holds {base}: "
                            f"record it with its cause, or take the growth out")
        elif value < base - NOISE:
            warnings.append(f"{key} shrank {value - base:+} B to {value}: record the saving so it stays saved")
    warnings += [f"{key} is in the baseline and no longer linked: record it as 0, which removes it"
                 for key in gone_modules(target, baseline, modules)]
    warnings += [f"{key} is listed dead and no longer linked: remove the entry" for key in gone_dead(target, dead_listed, modules)]
    return failures + dead_failures(target, modules, dead_listed) + refused_failures(target, modules, refused or {}), \
        warnings, rows


def refused_failures(target, modules, refused):
    """A refused module the image links, with what reaches it."""
    failures = []
    for name, why in sorted(refused.items()):
        row = modules.get(name)
        if row:
            reached = row["callers"][:3] or row["pulled_by"][:3] or ["nothing found"]
            failures.append(f"{target}/{name} links {row['flash']} B of a module the panel replaced ({why}), reached from "
                            f"{', '.join(reached)}: switch {row['switch'] or 'its caller'} off")
    return failures


def gone_dead(target, dead_listed, modules):
    """The dead listing's keys for this image's modules that it no longer links."""
    return [key for key in dead_listed if key.startswith(target + "/") and key.split("/", 1)[1] not in modules]


def gone_modules(target, baseline, modules):
    """The baseline's keys for this image's modules that it no longer links."""
    return [key for key in baseline if key.startswith(target + "/") and key.split("/", 1)[1] not in modules
            and not key.endswith("/" + TOTAL)]


def dead_failures(target, modules, dead_listed):
    """A module holding bytes no caller outside LVGL reaches that is not listed, and a listing a caller now reaches."""
    failures = []
    for name, row in modules.items():
        key = f"{target}/{name}"
        if row["dead"] and key not in dead_listed:
            how = f"switch {row['switch']} off" if row["switch"] and row["dead"] == row["flash"] else "patch it out"
            failures.append(f"{key} links {row['dead']} B no caller outside LVGL reaches (pulled in by "
                            f"{', '.join(row['pulled_by'][:3]) or 'nothing found'}): {how}, or list it under "
                            f"\"dead\" in {BASELINE.name} with a reason")
    for key in dead_listed:
        name = key.split("/", 1)[1]
        if key.startswith(target + "/") and name in modules and not modules[name]["dead"]:
            failures.append(f"{key} is listed dead and is used now: remove the entry")
    return failures


def summary(rows):
    out = ["| image/module | baseline | measured | delta | dead |", "|---|---:|---:|---:|---:|"]
    for key, base, value, delta, dead in rows:
        change = "new" if delta is None else f"{delta:+}"
        out.append(f"| {key} | {'' if base is None else base} | {value} | {change} | {dead or ''} |")
    return "\n".join(out)


def report(rows, failures, moved, warnings):
    shown = [row for row in rows if row[0].endswith("/" + TOTAL) or row[3] is None or abs(row[3]) > NOISE or row[4]]
    publish(summary(rows), failures, moved, "LVGL linked against the baseline (CAP-8): totals, modules moved or dead",
            "lvglcensus.py", summary(shown), warnings)


def command_measure(arguments):
    records = []
    for directory in arguments.build_directories:
        modules, chip = measure(directory), sizerecords.chip_of(directory)
        records += sizerecords.part_records(chip, "lvgl", {name: row["flash"] for name, row in modules.items()})
        records += sizerecords.part_records(chip, "lvgl_unreached", {name: row["dead"] for name, row in modules.items() if row["dead"]})
    print(sizerecords.render(records, arguments.format))
    return 0


def command_check(arguments):
    baseline, dead_listed, refused = load_baseline()
    failures, warnings, rows, moved = check_built(arguments.built, measure, functools.partial(compare, refused=refused),
                                                  baseline, dead_listed)
    failures += raises_unnamed(arguments, baseline, line_of, BASELINE.relative_to(ROOT).as_posix())
    report(rows, failures, moved, warnings)
    return 1 if failures else 0


def check_built(built_file, measure_image, compare_image, baseline, listed):
    """(failures, warnings, rows, moved) of each image CI built against the baseline; moved are its record figures."""
    failures, warnings, rows, moved = [], [], [], []
    for target, measured in measure_built(built_file, measure_image):
        target_failures, target_warnings, target_rows = compare_image(target, measured, baseline, listed)
        failures += target_failures
        warnings += target_warnings
        rows += target_rows
        moved += [f"{key}={value}" for key, _, value, delta, _ in target_rows if delta is None or abs(delta) > NOISE]
        moved += [f"{key}=0" for key in gone_modules(target, baseline, measured)]
    return failures, warnings, rows, moved


def measure_built(built_file, measure_image=measure):
    """(target, what measure_image returns) for each image CI built, measured side by side."""
    targets = built_targets(built_file)
    with concurrent.futures.ProcessPoolExecutor(max_workers=min(4, len(targets))) as pool:
        return list(zip(targets, pool.map(measure_image, [SETS / target / "ship" / "build" for target in targets])))


def lower_figures(target, rows, modules, baseline, why=LOWERED_WHY):
    """The baseline with each figure that fell set to what the image links and each module no
    longer linked dropped; nothing else moves."""
    at = measured_at(head_ok=True)
    lowered = {**baseline, **{key: [value, attributed(why, base, value, at)] for key, base, value, delta, _ in rows
                              if delta is not None and delta < -NOISE}}
    for key in gone_modules(target, baseline, modules):
        del lowered[key]
    return lowered


def command_lower(arguments):
    baseline, dead_listed, refused = load_baseline()
    for target, modules in measure_built(arguments.built):
        baseline = lower_figures(target, compare(target, modules, baseline, dead_listed)[2], modules, baseline)
        for key in gone_dead(target, dead_listed, modules):
            del dead_listed[key]
    write_baseline(baseline, dead_listed, refused)
    return 0


def command_record(arguments):
    check_why(arguments.why)
    figures, dead, refused = load_baseline() if BASELINE.exists() else ({}, {}, {})
    record_assignments(arguments, BASELINE, figures, line_of, "TARGET/MODULE")
    write_baseline(figures, dead, refused)
    return 0


def made_up_image(extra_use=False, textarea_called=False):
    """A map and objdump text of a tiny image: main calls lv_label_create; the theme's type check names the
    textarea class; extra_use adds a call to lv_arc_create from main, textarea_called a textarea created through its class."""
    lvgl = "esp-idf/lvgl__lvgl/liblvgl__lvgl.a"
    entries = [(".text.main", 0x40, "esp-idf/main/libmain.a(main.c.obj)"),
               (".text.lv_label_create", 0x200, f"{lvgl}(lv_label.c.obj)"),
               (".rodata.lv_label_class", 0x24, f"{lvgl}(lv_label.c.obj)"),
               (".text.theme_apply", 0x100, f"{lvgl}(lv_theme_default.c.obj)"),
               (".text.lv_textarea_constructor", 0x1000, f"{lvgl}(lv_textarea.c.obj)"),
               (".rodata.lv_textarea_class", 0x24, f"{lvgl}(lv_textarea.c.obj)")]
    if extra_use:
        entries.append((".text.lv_arc_create", 0x300, f"{lvgl}(lv_arc.c.obj)"))
    map_text = "Linker script and memory map\n\n.flash.text     0x42000000   0x2000\n" + "".join(
        f" {section}\n                0x42000000   {size:#x} {where}\n" for section, size, where in entries)

    def member(name, symbols, relocations):
        text = f"{name}:     file format elf32-littleriscv\n\nSYMBOL TABLE:\n"
        text += "".join(f"00000000 g     F {section}\t00000010 {symbol}\n" for symbol, section in symbols)
        for section, targets in relocations.items():
            text += f"\nRELOCATION RECORDS FOR [{section}]:\nOFFSET   TYPE              VALUE\n"
            text += "".join(f"00000004 R_RISCV_CALL_PLT  {target}\n" for target in targets)
        return text
    main_calls = ["lv_label_create", "theme_apply"] + (["lv_arc_create"] if extra_use else []) + (
        ["lv_textarea_class"] if textarea_called else [])
    text = "In archive esp-idf/main/libmain.a:\n\n" + member("main.c.obj", [("main", ".text.main")],
                                                           {".text.main": main_calls})
    text += f"\nIn archive {lvgl}:\n\n" + member("lv_label.c.obj", [("lv_label_create", ".text.lv_label_create"),
                                                                    ("lv_label_class", ".rodata.lv_label_class")],
                                                 {".text.lv_label_create": ["lv_label_class"]})
    text += member("lv_theme_default.c.obj", [("theme_apply", ".text.theme_apply")],
                   {".text.theme_apply": ["lv_textarea_class"]})
    text += member("lv_textarea.c.obj", [("lv_textarea_constructor", ".text.lv_textarea_constructor"),
                                         ("lv_textarea_class", ".rodata.lv_textarea_class")],
                   {".rodata.lv_textarea_class": ["lv_textarea_constructor"]})
    if extra_use:
        text += member("lv_arc.c.obj", [("lv_arc_create", ".text.lv_arc_create")], {})
    sources = {"lv_label.c.obj": "src/widgets/label/lv_label.c", "lv_textarea.c.obj": "src/widgets/textarea/lv_textarea.c",
               "lv_theme_default.c.obj": "src/themes/default/lv_theme_default.c", "lv_arc.c.obj": "src/widgets/arc/lv_arc.c"}
    linked, _ = map_sections(map_text)
    return census(linked, parse_symbol_dump(text, set(linked)), sources)


def command_selftest(_arguments):
    target = "esp32c3-4mb"
    modules = made_up_image()
    baseline = {key: [value, "CAP-8: selftest"] for key, value in figures_of(target, modules).items()}
    listed = {f"{target}/widget-textarea": "CAP-8: selftest"}
    textarea = modules.get("widget-textarea", {})
    grown = {**modules, "widget-label": {**modules["widget-label"], "flash": modules["widget-label"]["flash"] + 1024}}
    label = modules["widget-label"]
    saved = {**modules, "widget-label": {**label, "flash": label["flash"] - 1024}}
    grown_textarea = {"widget-textarea": {**textarea, "flash": textarea["flash"] + 1024}}
    with_unlinked = {**baseline, f"{target}/widget-arc": [768, "CAP-8: selftest"]}
    unlinked = compare(target, modules, with_unlinked, listed)
    lowered = lower_figures(target, compare(target, saved, with_unlinked, listed)[2], saved, with_unlinked)
    without_textarea = {name: row for name, row in modules.items() if name != "widget-textarea"}
    gone_dead_case = compare(target, without_textarea, baseline, listed)
    cases = [
        ("the theme's type check alone leaves textarea dead", textarea.get("dead") != textarea.get("flash"), False),
        ("every byte falls in one module", sum(row["flash"] for row in modules.values()) != 0x200 + 0x24 + 0x100 + 0x1000 + 0x24, False),
        ("a module's code is its executable sections alone: its class table is flash, not code",
         label["flash"] != 0x200 + 0x24 or label["code"] != 0x200, False),
        ("unchanged passes", compare(target, modules, baseline, listed)[0], False),
        ("a saving does not fail", compare(target, saved, baseline, listed)[0], False),
        ("a saving warns", not compare(target, saved, baseline, listed)[1], False),
        ("a module no longer linked warns and does not fail", unlinked[0] or not unlinked[1], False),
        ("a saving next to growth in another module still fails",
         [failure for failure in compare(target, {**saved, **grown_textarea}, baseline, listed)[0] if "grew" in failure], True),
        ("lowering leaves no saving to warn of", compare(target, saved, lowered, listed)[1], False),
        ("lowering never raises a figure", [key for key in lowered if lowered[key][0] > with_unlinked[key][0]], False),
        ("a listed dead module no longer linked warns and does not fail", gone_dead_case[0] or not gone_dead_case[1], False),
        ("lowering drops a module no longer linked", [key for key in lowered if key.endswith("/widget-arc")], False),
        ("an extra LVGL use fails", compare(target, made_up_image(extra_use=True), baseline, listed)[0], True),
        ("1 KB more in one module fails", compare(target, grown, baseline, listed)[0], True),
        ("a dead module not listed fails", compare(target, modules, baseline, {})[0], True),
        ("a refused module the image links fails",
         compare(target, modules, baseline, listed, {"widget-label": "CAP-1: selftest"})[0], True),
        ("a refused module the image does not link passes",
         compare(target, modules, baseline, listed, {"widget-arc": "UI-124: selftest"})[0], False),
        ("a listed dead module a caller now reaches fails",
         compare(target, made_up_image(textarea_called=True), baseline, listed)[0], True),
    ]
    return selftest_result(cases + merged_cases() + growth_cases(target, modules, baseline, listed)
                           + record_cases(f"{target}/{TOTAL}", baseline[f"{target}/{TOTAL}"][0], line_of))


def merged_cases():
    """A merged section read from a made-up map: the pool on its first member, outside LVGL, and LVGL's after it."""
    head, label = "esp-idf/esp_stdio/libesp_stdio.a(stdio_vfs.c.obj)", f"esp-idf/lvgl__lvgl/{LVGL_ARCHIVE}(lv_label.c.obj)"
    map_text = ("Linker script and memory map\n\n.flash.rodata   0x3c000000   0x400\n"
                f" .rodata.vfs_open.str1.4\n                0x3c000000      0x3f0 {head}\n"
                "                                 0x7e (size before relaxing)\n"
                f" .rodata.lv_label_set_text.str1.4\n                0x3c0003f0        0x0 {label}\n"
                "                                 0x30 (size before relaxing)\n"
                f" .srodata.cst8  0x3c0003f0       0x10 {label}\n"
                "                                  0x8 (size before relaxing)\n")
    linked = map_sections(map_text)[0]
    found = (linked[head].get(".rodata.vfs_open.str1.4"), linked[label].get(".rodata.lv_label_set_text.str1.4"),
             linked[label].get(".srodata.cst8"))
    return [("a merged string or constant section counts at its own size before merging, the pool's first member too",
             found != ((0x7e, True), (0x30, True), (0x8, True)), False)]


def growth_cases(target, modules, baseline, listed):
    """One byte more in one module: refused until recorded, naming the module, passing once its figure and the total hold it."""
    label = modules["widget-label"]
    one_more = {**modules, "widget-label": {**label, "flash": label["flash"] + 1}}
    recorded = {**baseline, **{key: [baseline[key][0] + 1, "CAP-8: selftest"] for key in baseline
                               if key.endswith(("/widget-label", "/" + TOTAL))}}
    return [("1 B more in one module that is not recorded fails, naming it",
             [failure for failure in compare(target, one_more, baseline, listed)[0]
              if failure.startswith(f"{target}/widget-label grew +1 B")], True),
            ("1 B more that is recorded passes", compare(target, one_more, recorded, listed)[0], False)]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = budget_commands(parser, command_check, command_record, command_lower, command_selftest, "TARGET/MODULE=BYTES")
    measure_parser = commands.add_parser("measure", help="LVGL per module of linked images")
    measure_parser.add_argument("build_directories", nargs="+")
    sizerecords.add_format(measure_parser)
    measure_parser.set_defaults(run=command_measure)
    return run_command(parser, argv, "lvglcensus")


if __name__ == "__main__":
    sys.exit(main())
