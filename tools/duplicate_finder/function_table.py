"""The function table: source rows joined to the image's DWARF, then to tags and host Ir.

table.json, per row: linked = symbol (own out-of-line code), inlined (only inline copies), symbol+inlined, or
not_built (no code in the image). bytes_own = DWARF high_pc - low_pc summed over out-of-line copies; bytes_inl =
summed bytes of its inline copies, counted inside the callers they sit in. LVGL rows are kept only with code in
the image. A previous run's tags carry over where file name, function name and body hash are equal.
"""
import collections
import csv
import glob
import json
import os
import re

COLUMNS = ['id', 'source', 'file', 'line', 'end', 'name', 'loc', 'body_hash', 'linked', 'bytes_own', 'bytes_inlined',
           'inline_copies', 'inline_callers', 'tag1', 'tag2', 'family1', 'family2', 'inputs', 'outputs', 'job',
           'tag_from', 'host_ir_sum', 'host_docs_executing', 'host_top_docs', 'loops', 'callees', 'consts', 'tag_ok']
TAG_FIELDS = ('tag1', 'tag2', 'inputs', 'outputs', 'job')


def relative(path):
    """A DWARF file name as a table file name: lumilang/... or lvgl/... (patched LVGL counts as LVGL)."""
    path = os.path.normpath(re.sub(r'/lvgl-patched-[0-9a-f]+/src/', '/lvgl__lvgl/src/', path or '?'))
    if '/lumilang/' in path:
        return 'lumilang/' + path.split('/lumilang/', 1)[1]
    if '/lvgl__lvgl/src/' in path:
        return 'lvgl/' + path.split('/lvgl__lvgl/src/', 1)[1]
    return path


def read_vocabulary(path):
    """TAG -> (family, meaning) from a TAG<TAB>FAMILY<TAB>meaning file; # lines are comments."""
    vocabulary = {}
    with open(path) as source:
        for line in source:
            if line.strip() and not line.startswith('#'):
                tag, family, meaning = line.rstrip('\n').split('\t', 2)
                vocabulary[tag] = (family, meaning)
    return vocabulary


def read_rows(path):
    with open(path) as source:
        return list(csv.DictReader(source, delimiter='\t'))


def _image_code(dwarf_path):
    with open(dwarf_path) as source:
        dwarf = json.load(source)
    own = collections.defaultdict(list)
    for entry in dwarf['concrete']:
        own[(relative(entry['file']), entry['name'])].append((entry['bytes'], entry['addr']))
    inline = collections.defaultdict(list)
    for entry in dwarf['inlined']:
        inline[(relative(entry['file']), entry['name'])].append((entry['bytes'], entry['caller']))
    return own, inline


def _linked(own_bytes, inline_copies):
    """An inline copy counts even at 0 bytes: the call was folded into its caller."""
    if own_bytes and inline_copies:
        return 'symbol+inlined'
    return 'symbol' if own_bytes else 'inlined' if inline_copies else 'not_built'


def _carried(previous, vocabulary):
    """Tags of a previous TABLE.tsv by (file name, function name, body hash), only where still valid."""
    carried = {}
    for row in read_rows(previous) if previous else []:
        tags = (row['tag1'], row['tag2'])
        if row['tag_ok'] == '1' and tags[0] in vocabulary and tags[1] in set(vocabulary) | {'-'}:
            carried[(os.path.basename(row['file']), row['name'], row['body_hash'])] = {key: row[key] for key in TAG_FIELDS}
    return carried


def _with_code(row, copies, inlines):
    """The row with its image code: own bytes, inline bytes, inline copies and their most frequent callers."""
    own_bytes, inline_bytes = sum(size for size, _ in copies), sum(size for size, _ in inlines)
    callers = collections.Counter(caller for _, caller in inlines)
    names = ' '.join(str(name) for name, _ in callers.most_common(6))
    row.update(linked=_linked(own_bytes, len(inlines)), bytes_own=own_bytes, bytes_inl=inline_bytes,
               inl_copies=len(inlines), inl_callers=names + (f' +{len(callers) - 6}' if len(callers) > 6 else ''))
    return row


def build(run, previous=None, vocabulary=None):
    """functions.jsonl + dwarf.json -> table.json; returns counts by (source, linked) and the carried count."""
    own, inline = _image_code(os.path.join(run, 'dwarf.json'))
    carried = _carried(previous, vocabulary or {})
    rows, seen = [], collections.Counter()
    with open(os.path.join(run, 'functions.jsonl')) as source:
        for line in source:
            row = json.loads(line)
            key = (row['file'], row['name'])
            seen[key] += 1
            # a name defined twice in one file (#if arms) gets the image's code once, on its first definition
            code = (own.get(key, []), inline.get(key, [])) if seen[key] == 1 else ([], [])
            row = _with_code(row, *code)
            if row['src'] == 'lvgl' and row['linked'] == 'not_built':
                continue
            row['carried'] = carried.get((os.path.basename(row['file']), row['name'], row['hash']))
            rows.append(row)
    for number, row in enumerate(rows, 1):
        row['id'] = f'G{number:04d}'
    have = {(row['file'], row['name']) for row in rows}
    missing = sorted(((key, sum(size for size, _ in value)) for key, value in own.items()
                      if key not in have and key[0].startswith(('lumilang/', 'lvgl/'))), key=lambda item: -item[1])
    with open(os.path.join(run, 'table.json'), 'w') as out:
        json.dump(rows, out)
    with open(os.path.join(run, 'dwarf_without_source.json'), 'w') as out:
        json.dump(missing, out)
    return collections.Counter((row['src'], row['linked']) for row in rows), sum(1 for row in rows if row['carried'])


def load(run):
    with open(os.path.join(run, 'table.json')) as source:
        return json.load(source)


def new_tags(run):
    """Haiku's rows from out/tag*.tsv: id -> tag1, tag2, inputs, outputs, job."""
    tags = {}
    for path in sorted(glob.glob(os.path.join(run, 'out', 'tag*.tsv'))):
        with open(path, errors='replace') as source:
            for line in source:
                fields = [field.strip() for field in line.rstrip('\n').split('\t')]
                if len(fields) >= 6 and re.match(r'G\d{4}$', fields[0]):
                    tags[fields[0]] = dict(zip(TAG_FIELDS, fields[1:6]))
    return tags


def _tags_of(row, tags):
    if row['id'] in tags:
        return tags[row['id']], 'haiku'
    if row.get('carried'):
        return row['carried'], 'carried'
    return dict.fromkeys(TAG_FIELDS, ''), 'untagged' if row['linked'] != 'not_built' else 'not_in_image'


def _line(row, tag, origin, vocabulary, measured):
    first, second = tag['tag1'], tag['tag2'] or '-'
    valid = first in vocabulary and (second == '-' or second in vocabulary)
    family = {name: entry[0] for name, entry in vocabulary.items()}
    top = ' '.join(f'{os.path.basename(doc)}={count}' for doc, count in measured.get('top', [])[:3])
    return [row['id'], row['src'], row['file'], row['line'], row['end'], row['name'], row['loc'], row['hash'],
            row['linked'], row['bytes_own'], row['bytes_inl'], row['inl_copies'], row['inl_callers'], first, second,
            family.get(first, ''), family.get(second, '-'), tag['inputs'], tag['outputs'],
            tag['job'].replace('\t', ' '), origin, measured.get('ir', 0), measured.get('docs', 0), top, row['loops'],
            ' '.join(row['callees'])[:300], ' '.join(row['consts'])[:120], '1' if valid else '0'], valid


def join(run, vocabulary):
    """table.json + tags + fn_ir.json (if measured) -> TABLE.tsv; returns counts by (tag origin, valid)."""
    tags = new_tags(run)
    measured = {}
    if os.path.exists(os.path.join(run, 'fn_ir.json')):
        with open(os.path.join(run, 'fn_ir.json')) as source:
            measured = json.load(source)['functions']
    counts = collections.Counter()
    with open(os.path.join(run, 'TABLE.tsv'), 'w') as out:
        out.write('\t'.join(COLUMNS) + '\n')
        for row in load(run):
            tag, origin = _tags_of(row, tags)
            fields, valid = _line(row, tag, origin, vocabulary, measured.get(row['id'], {}))
            counts[(origin, valid)] += 1
            out.write('\t'.join(map(str, fields)) + '\n')
    return counts
