"""Every function the linked image holds, from its DWARF: out-of-line copies and inline copies with their caller.

Needs pyelftools (ESP-IDF's python environment has it). An inline copy's bytes include the copies nested in it.
"""
import json
import os

KEEP_UNITS = ('lumilang/engine', 'lumilang/ports', 'lvgl')


def _text(value):
    return value.decode() if isinstance(value, bytes) else value


def _file_names(dwarf, unit):
    """The unit's line-table file list and its DWARF version (file indices are 0-based from version 5)."""
    program = dwarf.line_program_for_CU(unit)
    if not program:
        return [], 4
    version = program.header['version']
    directories = [_text(entry) for entry in program.header['include_directory']]
    names = []
    for entry in program.header['file_entry']:
        index = entry.dir_index
        if version >= 5:
            directory = directories[index] if index < len(directories) else ''
        else:
            directory = directories[index - 1] if 0 < index <= len(directories) else ''
        names.append(os.path.join(directory, _text(entry.name)))
    return names, version


class Unit:
    """One compile unit: names a DIE through its origin chain and sizes it."""

    def __init__(self, dwarf, unit):
        self.unit = unit
        self.ranges = dwarf.range_lists()
        self.files, self.version = _file_names(dwarf, unit)
        name = unit.get_top_DIE().attributes.get('DW_AT_name')
        self.name = _text(name.value) if name else ''

    def file(self, index):
        if self.version >= 5:
            return self.files[index] if 0 <= index < len(self.files) else '?'
        return self.files[index - 1] if 0 < index <= len(self.files) else '?'

    def origin(self, die):
        """Name, declaring file and line, following abstract_origin and specification links."""
        name = file = line = None
        for _ in range(8):
            if die is None:
                break
            attributes = die.attributes
            if name is None and 'DW_AT_name' in attributes:
                name = _text(attributes['DW_AT_name'].value)
            if file is None and 'DW_AT_decl_file' in attributes:
                file = self.file(attributes['DW_AT_decl_file'].value) if die.cu is self.unit else '?'
            if line is None and 'DW_AT_decl_line' in attributes:
                line = attributes['DW_AT_decl_line'].value
            link = next((key for key in ('DW_AT_abstract_origin', 'DW_AT_specification') if key in attributes), None)
            die = die.get_DIE_from_attribute(link) if link else None
        return name, file, line

    def size(self, die):
        """Code bytes and lowest address, from low_pc/high_pc or a range list."""
        attributes = die.attributes
        if 'DW_AT_low_pc' in attributes and 'DW_AT_high_pc' in attributes:
            low = attributes['DW_AT_low_pc'].value
            high = attributes['DW_AT_high_pc']
            return (high.value if high.form != 'DW_FORM_addr' else high.value - low), low
        if 'DW_AT_ranges' not in attributes or self.ranges is None:
            return None, None
        offset = attributes['DW_AT_ranges'].value
        try:
            entries = self.ranges.get_range_list_at_offset(offset, cu=self.unit)
        except TypeError:
            entries = self.ranges.get_range_list_at_offset(offset)
        spans = [(entry.begin_offset, entry.end_offset) for entry in entries
                 if hasattr(entry, 'begin_offset') and entry.end_offset > entry.begin_offset]
        return sum(end - begin for begin, end in spans), min((begin for begin, _ in spans), default=None)


def _walk(unit, die, caller, concrete, inlined):
    for child in die.iter_children():
        if child.tag == 'DW_TAG_subprogram':
            size, low = unit.size(child)
            if size:
                name, file, line = unit.origin(child)
                concrete.append(dict(name=name, file=file, line=line, bytes=size, addr=low, cu=unit.name))
                _walk(unit, child, name, concrete, inlined)
            else:
                _walk(unit, child, caller, concrete, inlined)
        elif child.tag == 'DW_TAG_inlined_subroutine':
            size, _ = unit.size(child)
            name, file, line = unit.origin(child)
            inlined.append(dict(name=name, file=file, line=line, bytes=size or 0, caller=caller, cu=unit.name))
            _walk(unit, child, caller, concrete, inlined)
        elif child.tag == 'DW_TAG_lexical_block':
            _walk(unit, child, caller, concrete, inlined)


def read(elf_path, out_path, keep=KEEP_UNITS):
    try:
        from elftools.elf.elffile import ELFFile
    except ImportError as missing:
        raise SystemExit('dwarf needs pyelftools: run it with the ESP-IDF python (for example '
                         '/opt/esp/python_env/idf*_env/bin/python)') from missing
    concrete, inlined = [], []
    with open(elf_path, 'rb') as image:
        dwarf = ELFFile(image).get_dwarf_info()
        for compile_unit in dwarf.iter_CUs():
            unit = Unit(dwarf, compile_unit)
            if not keep or any(part in unit.name for part in keep):
                _walk(unit, compile_unit.get_top_DIE(), None, concrete, inlined)
    with open(out_path, 'w') as out:
        json.dump(dict(concrete=concrete, inlined=inlined), out)
    return len(concrete), len(inlined)
