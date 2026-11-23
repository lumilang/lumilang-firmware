"""The C functions of a source tree: where each starts and ends, its body hash, callees, constants and loops."""
import functools
import hashlib
import json
import os
import re

KEYWORDS = set("if for while switch return sizeof else do case defined typeof __typeof__ __attribute__ offsetof".split())
ATTRIBUTE = re.compile(r'__attribute__\s*\(\((?:[^()]|\([^()]*\))*\)\)')
HEAD = re.compile(r'([A-Za-z_]\w*)\s*\(([^;{}]*)\)\s*$', re.S)
NOT_FUNCTION = re.compile(r'\s*(typedef|struct|union|enum)\b[^()]*$')
SUFFIXES = ('.c', '.inc', '.h')


def _skip_quoted(text, start, keep):
    """End of the string or char literal at start; its text kept or blanked to spaces."""
    quote = text[start]
    end = start + 1
    while end < len(text) and text[end] != quote:
        if keep and text[end] == '\n':
            break
        end += 2 if text[end] == '\\' else 1
    end += 1
    body = text[start:end] if keep else quote + ' ' * max(0, end - start - 2) + quote
    return end, body


def blank_comments(text, keep_strings=True):
    """Comments removed, line numbers kept; string contents kept or blanked."""
    out = []
    at = 0
    while at < len(text):
        if text.startswith('//', at):
            stop = text.find('\n', at)
            at = len(text) if stop < 0 else stop
        elif text.startswith('/*', at):
            stop = text.find('*/', at + 2)
            stop = len(text) if stop < 0 else stop + 2
            out.append(re.sub(r'[^\n]', ' ', text[at:stop]))
            at = stop
        elif text[at] in '"\'':
            at, body = _skip_quoted(text, at, keep_strings)
            out.append(body)
        else:
            out.append(text[at])
            at += 1
    return ''.join(out)


def code_only(text):
    """Comments, string contents and preprocessor lines (with continuations) blanked; offsets unchanged per line."""
    lines = []
    continued = False
    for line in blank_comments(text, keep_strings=False).split('\n'):
        if continued or line.lstrip().startswith('#'):
            continued = line.rstrip().endswith('\\')
            lines.append('')
        else:
            lines.append(line)
    return '\n'.join(lines)


def _closing_brace(code, opening):
    depth = 0
    for position in range(opening, len(code)):
        if code[position] == '{':
            depth += 1
        elif code[position] == '}':
            depth -= 1
            if depth == 0:
                return position
    return len(code) - 1


def _function_name(head):
    head = re.sub(r'\bLV_ATTRIBUTE_\w+', ' ', ATTRIBUTE.sub(' ', head))
    match = HEAD.search(head)
    if not match or '=' in head.split('(')[0] or NOT_FUNCTION.match(head) or match.group(1) in KEYWORDS:
        return None, head
    return match.group(1), head


def functions(path):
    """Top-level function definitions of one file: name, first and last line, body, signature."""
    with open(path, errors='replace') as source:
        code = code_only(source.read())
    found = []
    depth = 0
    head_start = 0
    position = 0
    while position < len(code):
        char = code[position]
        if char == '{' and depth == 0:
            name, head = _function_name(code[head_start:position])
            if name:
                end = _closing_brace(code, position)
                lead = len(code[head_start:position]) - len(code[head_start:position].lstrip())
                found.append(dict(name=name, line=code.count('\n', 0, head_start + lead) + 1,
                                  end=code.count('\n', 0, end) + 1, body=code[position:end + 1],
                                  sig=' '.join(head.split())))
                position = head_start = end + 1
                continue
        if char == '{':
            depth += 1
        elif char == '}':
            depth = max(0, depth - 1)
            head_start = position + 1 if depth == 0 else head_start
        elif char == ';' and depth == 0:
            head_start = position + 1
        position += 1
    return found


def facts(body):
    """Body hash (whitespace-normalised), callees, numeric constants of 3+ digits, loop count."""
    normal = re.sub(r'\s+', ' ', body).strip()
    callees = sorted(set(name for name in re.findall(r'\b([A-Za-z_]\w*)\s*\(', body) if name not in KEYWORDS))
    constants = sorted(set(re.findall(r'\b0x[0-9a-fA-F]{3,}\b|\b\d{3,}\b|\b\d+\.\d+f?\b', body)))
    loops = len(re.findall(r'\b(for|while)\b', body))
    return hashlib.md5(normal.encode()).hexdigest()[:10], callees, constants, loops


def extract(roots):
    """Rows for every function under each (source, prefix, directory); file names are prefix + path inside."""
    for source, prefix, root in roots:
        for directory, _, names in sorted(os.walk(root)):
            for name in sorted(names):
                if not name.endswith(SUFFIXES):
                    continue
                path = os.path.join(directory, name)
                for found in functions(path):
                    body_hash, callees, constants, loops = facts(found['body'])
                    yield dict(src=source, file=prefix + os.path.relpath(path, root), line=found['line'],
                               end=found['end'], name=found['name'], loc=found['end'] - found['line'] + 1,
                               hash=body_hash, callees=callees, consts=constants, loops=loops, sig=found['sig'][:160])


def source_roots(run):
    """The two source trees of a run directory: LumiLang under src/lumilang, LVGL under src/lvgl/src."""
    return [('lumilang', 'lumilang/', os.path.join(run, 'src', 'lumilang')),
            ('lvgl', 'lvgl/', os.path.join(run, 'src', 'lvgl', 'src'))]


def source_path(run, file):
    """Where a table row's file lives in the run's copy of the source."""
    if file.startswith('lvgl/'):
        return os.path.join(run, 'src', 'lvgl', 'src', file[len('lvgl/'):])
    return os.path.join(run, 'src', file)


@functools.lru_cache(maxsize=None)
def clean_lines(path):
    with open(path, errors='replace') as source:
        return blank_comments(source.read()).split('\n')


def snippet(run, row, most=45):
    """Comment-free text of one row, blank lines dropped, cut after most lines."""
    lines = [line.rstrip() for line in clean_lines(source_path(run, row['file']))[row['line'] - 1:row['end']]
             if line.strip()]
    if len(lines) > most:
        lines = lines[:most] + [f'    ... ({len(lines) - most} more lines)']
    return '\n'.join(lines)


def write_functions(run):
    count = 0
    with open(os.path.join(run, 'functions.jsonl'), 'w') as out:
        for row in extract(source_roots(run)):
            out.write(json.dumps(row) + '\n')
            count += 1
    return count
