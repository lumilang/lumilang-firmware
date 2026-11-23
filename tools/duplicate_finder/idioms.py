"""Repeated expressions inside functions: a narrow grep list over the scan files, merged with Haiku's rows and clustered.

The grep patterns are narrow on purpose (precision over recall); they measure the Haiku pass's recall and add the
sites it missed. A site is (kind, file, line); found_by says haiku, grep or both.
"""
import collections
import glob
import os
import re

from callgrind import Ranges

PATTERNS = [(kind, re.compile(pattern)) for kind, pattern in [
    ('opa_scale', r'\*\s*255\s*\)?\s*/\s*100\b|\*\s*255\s*\+\s*50\s*\)\s*/\s*100'),
    ('opa_scale', r'\+\s*127\s*\)\s*/\s*255|/\s*255\b|\*\s*257\b|>>\s*8\s*\)?\s*;.*\bopa|\bopa\w*\s*\*\s*\w*opa\w*'),
    ('opa_scale', r'LV_OPA_MIX[23]|\bLV_OPA_MAX\b.*\*|\(\s*\w+\s*\*\s*\w*(opa|alpha|cover|mix)\w*\s*\)\s*>>\s*8'),
    ('round_div', r'\+\s*50\s*\)\s*/\s*100|\+\s*\w+\s*/\s*2\s*\)\s*/\s*\w+|\+\s*0\.5f?\b|\blroundf?\s*\(|'
                  r'\+\s*128\s*\)\s*>>\s*8|\+\s*\(1\s*<<\s*\(\w+\s*-\s*1\)\)'),
    ('percent_scale', r'\*\s*\w+\s*/\s*100\b(?!0)|/\s*100\.0f?|\*\s*0\.01f?'),
    ('clamp', r'(\w+)\s*<\s*(\w+)\s*\?\s*\2\s*:\s*\(?\s*\1\s*>\s*(\w+)\s*\?\s*\3|\bLV_CLAMP\s*\(|\bMIN\s*\(\s*MAX\s*\(|'
              r'\bMAX\s*\(\s*MIN\s*\(|LV_MIN\s*\(\s*LV_MAX|LV_MAX\s*\(\s*LV_MIN'),
    ('abs_sign', r'(\w+)\s*<\s*0\s*\?\s*-\s*\1\s*:\s*\1|\(\s*\w+\s*>\s*0\s*\)\s*-\s*\(\s*\w+\s*<\s*0\s*\)'),
    ('area_test', r'x2\s*-\s*\w*(->|\.)x1\s*\+\s*1|y2\s*-\s*\w*(->|\.)y1\s*\+\s*1'),
    ('area_intersect', r'(LV_MAX|MAX|max\w*)\s*\(\s*\w+(->|\.)x1\s*,\s*\w+(->|\.)x1|x1\s*>\s*\w+(->|\.)x1\s*\?\s*\w+(->|\.)x1'),
    ('area_join', r'(LV_MIN|MIN|min\w*)\s*\(\s*\w+(->|\.)x1\s*,\s*\w+(->|\.)x1'),
    ('parent_climb', r'(\w+)\s*=\s*[^;]*\b\1(->|\.)parent\b|->parent\s*==\s*TREE_NONE|\bwhile\s*\([^)]*parent|'
                     r'for\s*\([^;]*;[^;]*;\s*\w+\s*=\s*[^)]*parent'),
    ('child_loop', r'for\s*\([^;]*first\w*[^;]*;[^;]*;[^)]*next\w*|=\s*\w+(->|\.)first_child|(->|\.)next_sibling\b|'
                   r'lv_obj_get_child'),
    ('swap', r'(\w+)\s*=\s*(\w+)\s*;\s*\2\s*=\s*(\w+)\s*;\s*\3\s*=\s*\1\s*;'),
    ('angle_wrap', r'%\s*360\b|[+-]=\s*360\b|%\s*3600\b|\+=\s*3600'),
    ('align_up', r'\+\s*\(?\w+\s*-\s*1u?\)?\s*\)\s*&\s*~|\+\s*[37]u?\s*\)\s*&\s*~|\+\s*\w+\s*-\s*1u?\s*\)\s*/\s*\w+\s*\*'),
    ('hash_mix', r'\*\s*(31|33|16777619|0x01000193|2654435761|0x9e3779b1)u?\b|\^=\s*\w+\s*>>\s*(13|15|16|17)\b'),
    ('color_pack', r'>>\s*3\s*\)\s*<<\s*11|&\s*0x[fF]8\b|&\s*0x[fF][cC]\b|<<\s*11\b|0x07[eE]0|0xF800|0x001F'),
    ('fixed_point', r'>>\s*16\b|<<\s*16\b|\*\s*65536|/\s*65536'),
    ('wide_multiply', r'\(\s*(u?int64_t|long long)\s*\)\s*\w+\s*\*'),
    ('number_format', r"%\s*10\b.*\+\s*'0'|'0'\s*\+\s*\w+\s*%\s*10"),
    ('number_parse', r"\*\s*10\s*\+\s*\(?\s*\w+(\[[^\]]*\])?\s*-\s*'0'"),
    ('sqrt_loop', r'\bsqrtf?\s*\(|isqrt|_sqrt\w*\s*\(|root\w*\s*\('),
    ('utf8_decode', r'0x[cC]0\)\s*==\s*0x80|&\s*0x3[fF]\b.*<<\s*6|0xE0\)\s*==\s*0xC0'),
    ('lerp', r'\+\s*\(\s*\(?\s*(\w+)\s*-\s*(\w+)\s*\)?\s*\*\s*\w+\s*\)?\s*/\s*\w+'),
]]
KEPT_WORDS = ('for', 'while', 'if', 'parent', 'next', 'first', 'child')


def _scan_file(path):
    """The source file a scan file holds and its (line, code) pairs."""
    with open(path) as source:
        lines = source.read().split('\n')
    file = re.sub(r'\s*\(part \d+\)$', '', lines[0][2:].strip())
    pairs = []
    for line in lines[1:]:
        if '|' in line:
            number, code = line.split('|', 1)
            pairs.append((int(number), code))
    return file, pairs


def pattern_sites(run, rows):
    """out/idiomgrep.tsv: KIND, FILE:LINE, FUNCTION, SHAPE, 'grep' for each pattern hit in scan/."""
    ranges, names = Ranges(rows), {row['id']: row['name'] for row in rows}
    found = []
    for path in sorted(glob.glob(os.path.join(run, 'scan', '*.txt'))):
        file, pairs = _scan_file(path)
        for number, code in pairs:
            for kind, pattern in PATTERNS:
                if pattern.search(code):
                    row = ranges.find(file, number)
                    found.append((kind, f'{file}:{number}', names.get(row, '-'), re.sub(r'\s+', ' ', code.strip())[:100], 'grep'))
    os.makedirs(os.path.join(run, 'out'), exist_ok=True)
    with open(os.path.join(run, 'out', 'idiomgrep.tsv'), 'w') as out:
        out.writelines('\t'.join(fields) + '\n' for fields in found)
    return collections.Counter(fields[0] for fields in found)


def _resolve(place, known, by_base):
    match = re.match(r'(.+?):(\d+)', re.sub(r'\s*\(part \d+\)', '', place.strip()))
    if not match:
        return None, None
    file, line = match.group(1).strip(), int(match.group(2))
    for candidate in (file, 'lumilang/engine/' + file, 'lumilang/' + file, 'lvgl/' + file):
        if candidate in known:
            return candidate, line
    return by_base.get(os.path.basename(file)), line


def shape_key(shape):
    """A shape with names blanked to v and spaces dropped, so the same expression clusters across functions."""
    shape = re.sub(r'\s+', '', shape.strip().rstrip(';'))
    return re.sub(r'\b[A-Za-z_]\w*\b', lambda word: word.group(0) if word.group(0) in KEPT_WORDS else 'v', shape)[:60]


def _read_sites(run, rows):
    ranges, names = Ranges(rows), {row['id']: row['name'] for row in rows}
    known = set(ranges.by_file)
    by_base = {os.path.basename(file): file for file in known}
    sites = {}
    paths = sorted(glob.glob(os.path.join(run, 'out', 'idiom_*.tsv'))) + [os.path.join(run, 'out', 'idiomgrep.tsv')]
    for path in filter(os.path.exists, paths):
        who = 'grep' if path.endswith('idiomgrep.tsv') else 'haiku'
        with open(path, errors='replace') as source:
            for line in source:
                fields = line.rstrip('\n').split('\t')
                file, number = _resolve(fields[1], known, by_base) if len(fields) >= 4 else (None, None)
                if not file:
                    continue
                key = (fields[0].strip(), file, number)
                if key in sites:
                    sites[key]['by'] = sites[key]['by'] if sites[key]['by'] == who else 'both'
                    continue
                row = ranges.find(file, number)
                sites[key] = dict(kind=key[0], file=file, line=number, fid=row or '-', fn=names.get(row, '-'),
                                  shape=fields[3].strip(), by=who, note=fields[4].strip() if len(fields) > 4 else '')
    return list(sites.values())


def _write_clusters(out, sites):
    by_kind = collections.defaultdict(list)
    for site in sites:
        by_kind[site['kind']].append(site)
    for kind, group in sorted(by_kind.items(), key=lambda item: -len(item[1])):
        haiku = sum(site['by'] in ('haiku', 'both') for site in group)
        grepped = sum(site['by'] in ('grep', 'both') for site in group)
        out.write(f"## {kind}: {len(group)} sites in {len({site['fid'] for site in group})} functions, "
                  f"{len({site['file'] for site in group})} files (haiku {haiku}, grep {grepped}, "
                  f"both {sum(site['by'] == 'both' for site in group)})\n")
        shapes = collections.defaultdict(list)
        for site in group:
            shapes[shape_key(site['shape'])].append(site)
        for same in sorted(shapes.values(), key=lambda same: -len({site['fid'] for site in same})):
            if len({site['fid'] for site in same}) < 2:
                continue
            out.write(f"   [{len(same)} sites, {len({site['fid'] for site in same})} fns] {same[0]['shape'][:70]}\n")
            out.writelines(f"      {site['file']}:{site['line']} {site['fn']} ({site['by']})\n" for site in same[:12])


def merge(run, rows):
    """raw/idiom_sites.tsv and raw/idiom_clusters.txt (shapes seen in two or more functions); returns counts by finder."""
    sites = _read_sites(run, rows)
    os.makedirs(os.path.join(run, 'raw'), exist_ok=True)
    with open(os.path.join(run, 'raw', 'idiom_sites.tsv'), 'w') as out:
        out.write('kind\tfile:line\tfunction_id\tfunction\tfound_by\tshape\tnote\n')
        for site in sorted(sites, key=lambda site: (site['kind'], site['file'], site['line'])):
            out.write(f"{site['kind']}\t{site['file']}:{site['line']}\t{site['fid']}\t{site['fn']}\t{site['by']}\t"
                      f"{site['shape']}\t{site['note']}\n")
    with open(os.path.join(run, 'raw', 'idiom_clusters.txt'), 'w') as out:
        _write_clusters(out, sites)
    return collections.Counter(site['by'] for site in sites)
