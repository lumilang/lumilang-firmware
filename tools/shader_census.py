#!/usr/bin/env python3
"""shader_census - LumiLang's paint shader flash per kind, held to a soft budget per chip. @req CAP-14

    shader_census.py check (BUILD_DIR... | --built FILE) [--out FILE]
        each build's lumilang.c.obj against benchmarks/shader-budget.json: a kind or the total over its budget warns, a function
        or file-scope table of the paint files that no kind names fails; --out writes the kinds as size report records
    shader_census.py measure OBJECT                 bytes per function, table and kind of one object, as JSON
    shader_census.py selftest                       made-up objects under and over budget, and an unnamed function

Most kinds are inlined into a few functions (paint_row, paint_draw_in), so a link map cannot split them. Each code byte of
lumilang.c.obj is charged to the source line its DWARF line table gives it, the line to the paint function declared last
before it in that file, and the function to the kind that names it. Code of another file inlined into a paint function's
own section is that function's; a section's literal pool (Xtensa .literal.X) follows its code in proportion; a table is
charged by its DWARF variable, a function's static to the function, a file-scope one to the kind that lists it. The bytes
are the object's, before linker relaxation: an image's build and a LumiLang-objects build (CI-23) measure alike, so main and a
pull request that builds no image compare.
"""
import argparse
import bisect
import collections
import contextlib
import io
import json
import math
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sizerecords  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
BUDGET = ROOT / "benchmarks" / "shader-budget.json"
METRIC = "shader"
PAINT_FILES = ("lumilang_paint.inc", "lumilang_paint_math.h")
OBJECT = "lumilang.c.obj"
OUTSIDE = "(outside a function)"
INLINED = "(inlined from other files)"   # another file's code in a paint function's own section; the budget's `inlined_into` kind holds it
SECTION_SHIFT = 16   # a relocated address is section index << 16 plus the offset; relocated() refuses an object this does not fit
CODE_PREFIXES = (".text.", ".iram1.", ".literal.")


class Refused(Exception):
    pass


# --- reading the object ---------------------------------------------------------------------------------------------

def _patch(raw, offset, kind, value, riscv):
    """Apply one debug-section relocation in place: the field widths and operations of R_*_32 and the RISC-V label differences."""
    if kind == 1:   # R_*_32; Xtensa's is in place, the field already holding part of the sum
        held = 0 if riscv else struct.unpack_from("<I", raw, offset)[0]
        struct.pack_into("<I", raw, offset, (held + value) & 0xFFFFFFFF)
    elif riscv and kind in (33, 34, 35, 37, 38, 39, 54, 55, 56):   # ADD8/16/32, SUB8/16/32, SET8/16/32
        width = {33: 1, 34: 2, 35: 4, 37: 1, 38: 2, 39: 4, 54: 1, 55: 2, 56: 4}[kind]
        form = {1: "<B", 2: "<H", 4: "<I"}[width]
        current = struct.unpack_from(form, raw, offset)[0]
        found = current + value if kind in (33, 34, 35) else current - value if kind in (37, 38, 39) else value
        struct.pack_into(form, raw, offset, found & ((1 << (8 * width)) - 1))
    elif riscv and kind in (52, 53):   # SUB6, SET6: the low six bits of a byte
        current = raw[offset]
        low = ((current & 0x3F) - value) if kind == 52 else value
        raw[offset] = (current & 0xC0) | (low & 0x3F)
    elif not riscv and kind in (0, 57, 58, 59):
        pass   # Xtensa NONE and PDIFF: the field already holds the unrelaxed difference
    else:
        raise Refused(f"a debug relocation of type {kind} this reader does not apply")


def relocated(path):
    """(ELFFile, sections, symbols) of a relocatable object whose debug sections have their relocations applied by hand."""
    from elftools.elf.constants import SH_FLAGS
    from elftools.elf.elffile import ELFFile
    from elftools.elf.relocation import RelocationSection
    raw = bytearray(Path(path).read_bytes())
    elf = ELFFile(io.BytesIO(bytes(raw)))
    riscv = elf["e_machine"] == "EM_RISCV"
    sections = list(elf.iter_sections())
    symbols = list(elf.get_section_by_name(".symtab").iter_symbols())
    widest = max(section["sh_size"] for section in sections if section["sh_flags"] & SH_FLAGS.SHF_ALLOC)
    if len(sections) >> SECTION_SHIFT or widest >> SECTION_SHIFT:
        raise Refused(f"{path}: {len(sections)} sections, the widest {widest} B: a relocated address holds at most 65,535 of each")

    def address(symbol_index):
        symbol = symbols[symbol_index]
        index = symbol["st_shndx"]
        if isinstance(index, int) and index and sections[index]["sh_flags"] & SH_FLAGS.SHF_ALLOC:
            return (index << SECTION_SHIFT) + symbol["st_value"]
        return symbol["st_value"]
    for table in sections:
        if isinstance(table, RelocationSection) and table.name.startswith(".rela.debug_"):
            base = sections[table["sh_info"]]["sh_offset"]
            for entry in table.iter_relocations():
                _patch(raw, base + entry["r_offset"], entry["r_info_type"], address(entry["r_info_sym"]) + entry["r_addend"], riscv)
    return ELFFile(io.BytesIO(bytes(raw))), sections, symbols


def _file_names(program, version):
    """{DWARF file index: base name} of one line program (DWARF 5 counts from 0, earlier versions from 1)."""
    first = 0 if version >= 5 else 1
    return {index + first: entry.name.decode().rsplit("/", 1)[-1] for index, entry in enumerate(program["file_entry"])}


def _named(die):
    """(name, file index, line) of a DIE, through its abstract origin or specification."""
    for _ in range(4):
        attributes = die.attributes
        origin = next((key for key in ("DW_AT_abstract_origin", "DW_AT_specification") if key in attributes), None)
        if "DW_AT_name" in attributes or origin is None:
            break
        die = die.get_DIE_from_attribute(origin)
    found = {key: die.attributes[key].value for key in ("DW_AT_name", "DW_AT_decl_file", "DW_AT_decl_line") if key in die.attributes}
    name = found.get("DW_AT_name")
    return name.decode() if name else None, found.get("DW_AT_decl_file"), found.get("DW_AT_decl_line", 0)


def _address_of(die):
    """The relocated address of a variable that lives at a fixed address (DW_OP_addr), else None."""
    location = die.attributes.get("DW_AT_location")
    if location is None or not isinstance(location.value, list) or len(location.value) != 5 or location.value[0] != 0x03:
        return None
    return struct.unpack("<I", bytes(location.value[1:5]))[0]


def _line_bytes(program, files, sections, lines):
    """Add each row's bytes of one line program to lines[(section, file, line)]: the distance to the next row of its sequence."""
    previous = None
    for entry in program.get_entries():
        state = entry.state
        if state is None:
            continue
        if previous is not None:
            size = state.address - previous.address
            if size > 0 and state.address >> SECTION_SHIFT == previous.address >> SECTION_SHIFT:
                lines[(sections[previous.address >> SECTION_SHIFT].name, files.get(previous.file), previous.line)] += size
        previous = None if state.end_sequence else state


class _Declarations:
    """The paint files' functions ({file: {(line, name)}}) and tables ([(name, owner function or None, bytes)]) of an object's DIEs."""

    def __init__(self, sections, symbols):
        self.sections, self.starts, self.tables = sections, collections.defaultdict(set), []
        self.sizes = {(symbol["st_shndx"], symbol["st_value"]): symbol["st_size"] for symbol in symbols
                      if symbol["st_info"]["type"] == "STT_OBJECT" and isinstance(symbol["st_shndx"], int)}

    def unit(self, top, files):
        for die in top.iter_children():
            if die.tag == "DW_TAG_variable":
                self.table(die, None, files)
            elif die.tag == "DW_TAG_subprogram" and "DW_AT_declaration" not in die.attributes:
                name, file_index, line = _named(die)
                if files.get(file_index) in PAINT_FILES and name:
                    self.starts[files[file_index]].add((line, name))
                    self.statics(die, name, files)

    def statics(self, die, owner, files):
        for child in die.iter_children():
            if child.tag == "DW_TAG_variable":
                self.table(child, owner, files)
            elif child.tag == "DW_TAG_lexical_block":
                self.statics(child, owner, files)

    def table(self, die, owner, files):
        place = _address_of(die)
        name, file_index, _ = _named(die)
        if place is None or files.get(file_index) not in PAINT_FILES:
            return
        index, offset = place >> SECTION_SHIFT, place & ((1 << SECTION_SHIFT) - 1)
        whole = self.sections[index]["sh_size"] if offset == 0 and index < len(self.sections) else 0
        self.tables.append((name, owner, self.sizes.get((index, offset), whole)))


def read_object(path):
    """What charge() needs of one object: {(section, file, line): bytes}, {file: [(line, function)]}, [(table, owner, bytes)] and
    {section: size} of its code sections."""
    elf, sections, symbols = relocated(path)
    dwarf = elf.get_dwarf_info(relocate_dwarf_sections=False)
    lines, declared = collections.Counter(), _Declarations(sections, symbols)
    for unit in dwarf.iter_CUs():
        program = dwarf.line_program_for_CU(unit)
        files = _file_names(program, unit["version"])
        _line_bytes(program, files, sections, lines)
        declared.unit(unit.get_top_DIE(), files)
    code = {section.name: section["sh_size"] for section in sections if section.name.startswith(CODE_PREFIXES)}
    return dict(lines), {file: sorted(found) for file, found in declared.starts.items()}, declared.tables, code


def function_of_section(section):
    """The function a code section holds: .text.paint_row.part.0 -> paint_row."""
    for prefix in CODE_PREFIXES:
        if section.startswith(prefix):
            return section[len(prefix):].split(".", 1)[0]
    return None


def charge(lines, starts, tables, code):
    """{"functions": {function: bytes}, "tables": {table: (owner, bytes)}}: every paint line to the function declared last before
    it in its file, another file's code in a paint function's own section to INLINED, and each literal pool after its code;
    a function the object declares and holds no code of is there with 0 B, so it too needs a kind."""
    owners = {file: ([line for line, _ in found], [name for _, name in found]) for file, found in starts.items()}
    paint = {name for _, names in owners.values() for name in names}
    functions, section_lines = collections.Counter(dict.fromkeys(paint, 0)), collections.Counter()
    per_section = collections.defaultdict(collections.Counter)
    for (section, file, line), size in lines.items():
        section_lines[section] += size
        if file in owners:
            numbers, names = owners[file]
            position = bisect.bisect_right(numbers, line) - 1
            owner = names[position] if position >= 0 else OUTSIDE
        elif function_of_section(section) in paint:
            owner = INLINED
        else:
            continue
        functions[owner] += size
        per_section[section][owner] += size
    for section, found in per_section.items():
        literal = ".literal." + section.split(".", 2)[2] if section.startswith(".text.") else None
        for owner, size in found.items():
            if literal in code:
                functions[owner] += code[literal] * size / section_lines[section]
    return {"functions": dict(functions), "tables": {name: (owner, size) for name, owner, size in tables}}


def found_paint(found, path):
    """charge()'s output, refused when it holds no paint function: a reader that found nothing has not measured."""
    if not any(size and name != OUTSIDE for name, size in found["functions"].items()):
        raise Refused(f"{path}: no code of {' or '.join(PAINT_FILES)} found in its DWARF line table")
    return found


def measure(path):
    return found_paint(charge(*read_object(path)), path)


# --- the budget --------------------------------------------------------------------------------------------------

def read_budget(path=BUDGET):
    return json.loads(Path(path).read_text())


def kind_of(budget):
    """{function or table: kind} of the budget's kinds; a name in two kinds is refused."""
    found = {}
    for kind, row in budget["kinds"].items():
        for name in row.get("functions", []) + row.get("tables", []):
            if name in found:
                raise Refused(f"{name} is in two kinds of the shader budget: {found[name]} and {kind}")
            found[name] = kind
    return found


def kinds(measured, budget):
    """({kind: bytes}, [unnamed function or file-scope table]): a function's static counts with its function."""
    owner = {**kind_of(budget), INLINED: budget["inlined_into"]}
    totals, unnamed = dict.fromkeys(budget["kinds"], 0.0), []
    for name, size in measured["functions"].items():
        if name in owner:
            totals[owner[name]] += size
        else:
            unnamed.append(name)
    for name, (function, size) in measured["tables"].items():
        holder = function if function is not None else name
        if holder in owner:
            totals[owner[holder]] += size
        elif function is None:
            unnamed.append(name)
    return {kind: round(size) for kind, size in totals.items()}, sorted(set(unnamed))


def verdict(chip, figures, budget):
    """(table lines, warnings) of one chip's {kind: bytes} against its budget."""
    if chip not in budget["total"]:
        raise Refused(f"{BUDGET.name} has no budget for {chip}")
    lines = [f"**{chip}** paint shader flash per kind (object bytes of {OBJECT}, {BUDGET.name})", "",
             "| kind | bytes | budget | room |", "|---|---:|---:|---:|"]
    warnings = []
    for kind, size in figures.items():
        limit = budget["kinds"][kind]["budget"][chip]
        lines.append(f"| {kind} | {size:,} | {limit:,} | {limit - size:+,} |")
        if size > limit:
            warnings.append(f"{chip}: shader kind {kind} is {size:,} B, {size - limit:,} B over its budget of {limit:,} B")
    total, limit = sum(figures.values()), budget["total"][chip]
    lines.append(f"| **total** | {total:,} | {limit:,} | {limit - total:+,} |")
    if total > limit:
        warnings.append(f"{chip}: the paint shader is {total:,} B, {total - limit:,} B over its total budget of {limit:,} B")
    return lines, warnings


def object_in(build_directory):
    found = sorted(Path(build_directory, "esp-idf", "lumilang").rglob(OBJECT))
    if len(found) != 1:
        raise Refused(f"{build_directory}: {len(found)} copies of {OBJECT} under esp-idf/lumilang, not one")
    return found[0]


def check(chips, budget, out=None):
    """chips: {chip: measure() output}. Prints each chip's table; returns 1 when a paint name is in no kind (warnings never fail)."""
    records, failed = [], 0
    for chip, measured in chips.items():
        figures, unnamed = kinds(measured, budget)
        lines, warnings = verdict(chip, figures, budget)
        print("\n".join(lines) + "\n")
        for warning in warnings:
            print(f"::warning::{warning}")
        for name in unnamed:
            print(f"::error::{chip}: {name} is defined in the paint files and is in no kind of benchmarks/{BUDGET.name}: add it to the kind it draws")
            failed = 1
        records += sizerecords.part_records(chip, METRIC, figures)
    if out:
        Path(out).parent.mkdir(parents=True, exist_ok=True)
        Path(out).write_text(json.dumps({"schema": 1, "records": records}, indent=0))
    return failed


def command_check(arguments):
    import imagebudget
    directories = list(arguments.builds)
    if arguments.built:
        directories += [imagebudget.SETS / target / "ship" / "build" for target in imagebudget.built_targets(arguments.built)]
    if not directories:
        raise Refused("no build directory and no --built file: nothing was measured, which is not a pass")
    return check({sizerecords.chip_of(directory): measure(object_in(directory)) for directory in directories}, read_budget(), arguments.out)


def command_measure(arguments):
    measured, budget = measure(arguments.object), read_budget()
    figures, unnamed = kinds(measured, budget)
    print(json.dumps({"kinds": figures, "unnamed": unnamed,
                      "functions": {name: round(size, 1) for name, size in sorted(measured["functions"].items())},
                      "tables": {name: list(row) for name, row in sorted(measured["tables"].items())}}, indent=1))
    return 0


# --- selftest ----------------------------------------------------------------------------------------------------

SELF_BUDGET = {"total": {"esp32s3": 300}, "inlined_into": "pipeline", "kinds": {
    "pipeline": {"functions": ["paint_row"], "tables": ["PAINT_BAYER"], "budget": {"esp32s3": 200}},
    "radial": {"functions": ["paint_radial_pixel"], "budget": {"esp32s3": 100}}}}


def _self_object(radial=40, extra=None, declared=None):
    """charge() input of a made-up object: paint_row inlines radial at lines 20-29 and a lumilang.c helper, plus a 16 B table."""
    starts = {"lumilang_paint_math.h": [(10, "paint_row"), (20, "paint_radial_pixel")] + ([(30, extra)] if extra else [])
              + ([(40, declared)] if declared else [])}
    lines = {(".text.paint_row", "lumilang_paint_math.h", 12): 100, (".text.paint_row", "lumilang_paint_math.h", 21): radial,
             (".text.paint_row", "lumilang.c", 500): 20, (".text.lumilang_draw", "lumilang.c", 900): 999}
    if extra:
        lines[(".text.paint_row", "lumilang_paint_math.h", 31)] = 8
    code = {".text.paint_row": 160 + radial, ".literal.paint_row": 16}
    return lines, starts, [("PAINT_BAYER", None, 16), ("maxima", "paint_radial_pixel", 12)], code


def _self_check(budget=SELF_BUDGET, **made_up):
    with io.StringIO() as text, contextlib.redirect_stdout(text):
        failed = check({"esp32s3": charge(*_self_object(**made_up))}, budget)
        return failed, text.getvalue()


def _refused(call):
    try:
        call()
    except Refused:
        return True
    return False


def _attribution_cases():
    """charge() and kinds() on the made-up object: where each byte goes."""
    measured = charge(*_self_object())
    functions = {name: round(size) for name, size in measured["functions"].items()}
    figures, unnamed = kinds(measured, SELF_BUDGET)
    return [
        ("a paint line goes to the function declared last before it, with its share of the literal pool",
         functions["paint_row"] == 100 + 10 and functions["paint_radial_pixel"] == 40 + 4),
        ("another file's code in a paint function's section is the inlined row's; outside one, it is no shader",
         functions[INLINED] == 20 + 2 and "lumilang_draw" not in functions),
        ("every byte of the paint section is charged once", math.isclose(sum(measured["functions"].values()), 160 + 16)),
        ("a file-scope table goes to the kind that lists it, a function's static to its function's kind, the inlined row to its kind",
         figures == {"pipeline": 110 + 22 + 16, "radial": 44 + 12} and unnamed == []),
        ("the records are a shader total and one part per kind", sizerecords.part_records("esp32s3", METRIC, figures)[0]["head"] == sum(figures.values())),
    ]


def _verdict_cases():
    """check() on made-up objects under and over budget, and with a paint name no kind holds."""
    under, under_text = _self_check()
    over, over_text = _self_check(radial=120)
    total_over, total_text = _self_check(budget={**SELF_BUDGET, "total": {"esp32s3": 250}}, radial=95)
    unnamed_failed, unnamed_text = _self_check(extra="paint_new_shape")
    empty_failed, empty_text = _self_check(declared="paint_unused")
    no_table = {**SELF_BUDGET, "kinds": {**SELF_BUDGET["kinds"], "pipeline": {**SELF_BUDGET["kinds"]["pipeline"], "tables": []}}}
    table_failed, table_text = _self_check(budget=no_table)
    return [
        ("under every budget: no warning, no failure", under == 0 and "::warning::" not in under_text and "::error::" not in under_text),
        ("a kind over its budget warns with its bytes and budget, and fails nothing",
         over == 0 and "shader kind radial is 140 B, 40 B over its budget of 100 B" in over_text and "::error::" not in over_text),
        ("the total over its budget warns, and fails nothing", total_over == 0 and "over its total budget of 250 B" in total_text),
        ("a function of the paint files in no kind fails, naming it", unnamed_failed == 1 and "paint_new_shape is defined in the paint files" in unnamed_text),
        ("a declared function with no code and no kind fails too", empty_failed == 1 and "paint_unused is defined in the paint files" in empty_text),
        ("a file-scope table in no kind fails, naming it", table_failed == 1 and "PAINT_BAYER is defined in the paint files" in table_text),
        ("a chip with no budget is refused, not passed", _refused(lambda: _self_check(budget={**SELF_BUDGET, "total": {}}))),
        ("a name in two kinds is refused", _refused(lambda: kind_of({"kinds": {"a": {"functions": ["paint_row"]}, "b": {"functions": ["paint_row"]}}}))),
        ("an object with no paint code is refused, not measured as 0 B",
         _refused(lambda: found_paint(charge({(".text.lumilang_draw", "lumilang.c", 1): 10}, {}, [], {}), "made-up.obj"))),
    ]


def selftest():
    cases = _attribution_cases() + _verdict_cases()
    bad = [name for name, ok in cases if not ok]
    for name in bad:
        print(f"BAD {name}")
    print(f"shader_census selftest: {len(cases) - len(bad)}/{len(cases)} ok")
    return 1 if bad else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    checking = commands.add_parser("check", help="each build's paint shader per kind against its budget")
    checking.add_argument("builds", nargs="*", help="build directories (panel/sets/<chip>/<set>/build)")
    checking.add_argument("--built", help="a file of the targets CI built, one per line: their panel/sets/<target>/ship/build")
    checking.add_argument("--out", help="write the kinds as size report records (tools/sizerecords.py) here")
    measuring = commands.add_parser("measure", help="one object's bytes per function, table and kind, as JSON")
    measuring.add_argument("object")
    commands.add_parser("selftest", help="made-up objects under and over budget, and an unnamed function")
    arguments = parser.parse_args(argv)
    try:
        if arguments.command == "selftest":
            return selftest()
        return command_check(arguments) if arguments.command == "check" else command_measure(arguments)
    except Refused as refusal:
        print(f"::error::shader_census: {refusal}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
