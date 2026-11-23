"""The files Haiku reads: a free-description sample, tag batches and comment-free scan files, plus each filled prompt.

Every batch file holds blocks '=== ID NAME (FILE:LINE)' and the function's code; a scan file holds 'LINE|code'.
The prompt templates live beside this file; {run} and {tags} are filled in, so no path is written by hand.
"""
import collections
import os
import random

import functions

HERE = os.path.dirname(os.path.abspath(__file__))


def _block(run, row, most=45):
    return f"=== {row['id']} {row['name']} ({row['file']}:{row['line']})\n{functions.snippet(run, row, most)}\n"


def fill(run, template, **values):
    """Write prompts/<template> with {run} and the given values filled in; returns its path."""
    with open(os.path.join(HERE, 'prompts', template)) as source:
        text = source.read()
    path = os.path.join(run, 'prompts', template)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w') as out:
        out.write(text.replace('{run}', os.path.abspath(run)).replace('{tags}', values.get('tags', '')))
    return path


def _write_batches(run, stem, groups):
    os.makedirs(os.path.join(run, 'prompts'), exist_ok=True)
    os.makedirs(os.path.join(run, 'out'), exist_ok=True)
    for number, group in enumerate(groups):
        with open(os.path.join(run, 'prompts', f'{stem}{number:02d}.txt'), 'w') as out:
            out.write('\n'.join(_block(run, row) for row in group))
    return len(groups)


def vocabulary_sample(run, rows, count=160, batches=2, seed=4463):
    """A seeded sample of built functions of 3+ lines, split into batches for free description."""
    built = [row for row in rows if row['linked'] != 'not_built' and row['loc'] >= 3]
    picked = random.Random(seed).sample(built, min(count, len(built)))
    size = -(-len(picked) // batches)
    fill(run, 'VOCAB.txt')
    return _write_batches(run, 'vocab', [picked[start:start + size] for start in range(0, len(picked), size)])


def tag_batches(run, rows, vocabulary, size=110):
    """Batches of the built rows that carry no tag yet, in file and line order."""
    todo = [row for row in sorted(rows, key=lambda row: (row['file'], row['line']))
            if row['linked'] != 'not_built' and not row.get('carried')]
    tags = '\n'.join(f'{tag}: {meaning}' for tag, (_, meaning) in vocabulary.items())
    fill(run, 'TAG.txt', tags=tags)
    return _write_batches(run, 'tag', [todo[start:start + size] for start in range(0, len(todo), size)]), len(todo)


def _scan_lines(run, file, ranges):
    """'LINE|code' for the file's non-blank lines, only inside ranges when ranges is given."""
    lines = functions.clean_lines(functions.source_path(run, file))
    kept = []
    for number, line in enumerate(lines, 1):
        inside = ranges is None or any(first <= number <= last for first, last in ranges)
        if inside and line.strip():
            kept.append(f'{number}|{line.rstrip()}\n')
    return kept


def _parts(file, lines, most):
    """One scan file, or several parts of at most `most` bytes cut at line boundaries."""
    parts, current, size = [], [], 0
    for line in lines:
        if current and size + len(line) > most:
            parts.append(current)
            current, size = [], 0
        current.append(line)
        size += len(line)
    parts.append(current)
    stem = file.replace('/', '__')
    if len(parts) == 1:
        return [(f'{stem}.txt', f'# {file}\n', parts[0])]
    return [(f'{stem}.part{number}.txt', f'# {file} (part {number})\n', part) for number, part in enumerate(parts, 1)]


def scan_files(run, rows, batch_bytes=150000):
    """scan/ files for every file holding a built function (LVGL: only its built functions' lines) and their batches."""
    built = collections.defaultdict(list)
    for row in rows:
        if row['linked'] != 'not_built':
            built[(row['src'], row['file'])].append((row['line'], row['end']))
    for directory in ('scan', 'prompts', 'out'):
        os.makedirs(os.path.join(run, directory), exist_ok=True)
    sizes = []
    for (source, file), ranges in sorted(built.items()):
        lines = _scan_lines(run, file, None if source == 'lumilang' else ranges)
        for name, header, part in _parts(file, lines, batch_bytes):
            with open(os.path.join(run, 'scan', name), 'w') as out:
                out.write(header + ''.join(part))
            sizes.append((source, name, len(header) + sum(len(line) for line in part)))
    batches = _pack(sizes, batch_bytes)
    with open(os.path.join(run, 'prompts', 'idiom_batches.txt'), 'w') as out:
        for name, size, files in batches:
            out.write(f"{name}\t{size}\t{' '.join(files)}\n")
    fill(run, 'IDIOM.txt')
    return len(sizes), len(batches)


def _pack(sizes, batch_bytes):
    """First-fit by size, largest first; LumiLang batches I00.., LVGL batches L00.."""
    batches = []
    for source, letter in (('lumilang', 'I'), ('lvgl', 'L')):
        bins = []
        for _, name, size in sorted((item for item in sizes if item[0] == source), key=lambda item: -item[2]):
            target = next((batch for batch in bins if batch[0] + size <= batch_bytes), None)
            if target is None:
                target = [0, []]
                bins.append(target)
            target[0] += size
            target[1].append(name)
        batches += [(f'{letter}{number:02d}', total, files) for number, (total, files) in enumerate(bins)]
    return batches
