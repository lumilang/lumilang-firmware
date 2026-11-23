"""Host callgrind self Ir per source line for every corpus document, then per table function.

The run is lvbase's measured one (tools/lvbase.py of the tree): native host render at -Os, --size 480x480 and
lvbase's COMMON flags, the document's state and lvbase's standard patch as --again-state, under its MEASURED
environment. The only build change is -g through a compiler wrapper, so callgrind names the source line and code
the compiler inlined counts for the inlined function; -g adds line tables, not code.
"""
import bisect
import collections
import concurrent.futures
import gzip
import importlib.util
import json
import os
import re
import sys
import time
from pathlib import Path

KEEP_FILES = re.compile(r'lumilang/(engine|include|ports)/|lvgl')
NAMED = re.compile(r'\((\d+)\)\s*(.*)')
LOAD_GATE = 16


class Profile:
    """One callgrind output read into self Ir per (file, line), per symbol, and the whole-process total."""

    def __init__(self):
        self.files, self.symbols = {}, {}
        self.lines, self.by_symbol = {}, collections.Counter()
        self.total = 0
        self.file = self.unit_file = self.symbol = None
        self.last = 0
        self.skip_cost = False

    def _name(self, table, rest):
        match = NAMED.match(rest)
        if not match:
            return rest
        if match.group(2):
            table[match.group(1)] = match.group(2)
        return table.get(match.group(1), '?')

    def _cost(self, line):
        parts = line.split()
        mark = parts[0]
        if mark[0] in '+-':
            self.last += int(mark)
        elif mark != '*':
            self.last = int(mark)
        if self.skip_cost:
            self.skip_cost = False
            return
        count = int(parts[1]) if len(parts) > 1 else 0
        self.total += count
        if self.file and KEEP_FILES.search(self.file):
            per_line = self.lines.setdefault(self.file, {})
            per_line[self.last] = per_line.get(self.last, 0) + count
        if self.symbol:
            self.by_symbol[self.symbol] += count

    def feed(self, line):
        if line[:1].isdigit() or line[:1] in ('+', '-', '*'):
            self._cost(line)
        elif line.startswith('fl='):
            self.unit_file = self.file = self._name(self.files, line[3:].strip())
        elif line.startswith(('fi=', 'fe=')):
            self.file = self._name(self.files, line[3:].strip())
        elif line.startswith('fn='):
            self.symbol = self._name(self.symbols, line[3:].strip())
            self.file = self.unit_file
        elif line.startswith(('cfl=', 'cfi=')):
            self._name(self.files, line[4:].strip())
        elif line.startswith('cfn='):
            self._name(self.symbols, line[4:].strip())
        elif line.startswith('calls='):
            self.skip_cost = True


def parse(path):
    """callgrind out file -> ({file: {line: self Ir}}, total Ir, {symbol: self Ir})."""
    profile = Profile()
    with open(path, errors='replace') as source:
        for line in source:
            profile.feed(line)
    return profile.lines, profile.total, dict(profile.by_symbol)


def _load_lvbase(tree):  # namecheck: ok the tool's file name
    location = importlib.util.spec_from_file_location('lvbase', tree / 'tools' / 'lvbase.py')
    module = importlib.util.module_from_spec(location)
    location.loader.exec_module(module)
    return module


def _build(baseline, tree, out):
    baseline.install_packages(tree)
    environment = baseline.host_compiler(tree)
    wrapper = out / 'cc-g'
    wrapper.write_text(f'#!/bin/sh\nexec {environment["HOSTCC"]} -g "$@"\n')
    wrapper.chmod(0o755)
    environment['HOSTCC'] = str(wrapper.resolve())
    build = "import sys; sys.path.insert(0, 'tools/wasmsim'); import metercal; metercal.build_native()"
    ran = baseline.run([sys.executable, '-c', build], tree, environment=environment)
    if ran.returncode:
        raise SystemExit('native build failed: ' + ran.stdout[-500:] + ran.stderr[-800:])


def _one(baseline, tree, out, native, item):
    index, name = item
    target = out / 'rows' / f'{index:04d}.json.gz'
    if target.exists():
        return name, 'cached'
    while os.getloadavg()[0] > LOAD_GATE:
        time.sleep(30)
    try:
        patch = baseline.pick_patch(tree, {'native': native}, name)
    except Exception:  # a document without a drawing state change runs build and draw only
        patch = None
    state = baseline.state_text(tree, name)
    command = [str(native.relative_to(tree)), '--size', '480x480', *baseline.COMMON]
    command += ['--state', json.dumps(json.loads(state))] if state else []
    command += ['--again-state', patch[1]] if patch else []
    output = out / 'scratch' / f'callgrind-{index}.out'
    started = time.time()
    ran = baseline.run(['valgrind', '--tool=callgrind', f'--callgrind-out-file={output}', *command,
                        '--doc', str(baseline.corpus_document(tree, name)), '--phases', '1'],
                       tree, timeout=1800, environment=baseline.MEASURED)
    report = baseline.phases_line(ran.stdout + ran.stderr)
    status = 'ok' if report and report.get('ok') else baseline.outcome(ran, report)
    lines, total, symbols = parse(output) if output.exists() else ({}, 0, {})
    output.unlink(missing_ok=True)
    row = dict(doc=name, idx=index, patch=patch[0] if patch else None, status=status, total_ir=total,
               seconds=round(time.time() - started, 1), command=' '.join(command[:4] + baseline.COMMON),
               lines={file: {str(line): count for line, count in counts.items()} for file, counts in lines.items()},
               fns={symbol: count for symbol, count in symbols.items() if count >= 1})
    with gzip.open(target, 'wt') as sink:
        json.dump(row, sink)
    return name, status


def run_corpus(tree, out, jobs=4, only=0, build=True):
    """Every corpus document plus EMPTY under callgrind, `jobs` at a time; rows already written are kept."""
    tree, out = Path(tree).resolve(), Path(out)
    (out / 'rows').mkdir(parents=True, exist_ok=True)
    (out / 'scratch').mkdir(exist_ok=True)
    baseline = _load_lvbase(tree)
    if build:
        _build(baseline, tree, out)
    corpus = ['EMPTY'] + list(baseline.load_module(tree, 'corpus_parity').documents(tree, None))
    corpus = corpus[:only] if only else corpus
    (out / 'documents.txt').write_text('\n'.join(corpus) + '\n')
    native = tree / 'tools/wasmsim/build/native/render'
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        work = [(baseline, tree, out, native, item) for item in enumerate(corpus)]
        for number, (name, status) in enumerate(pool.map(lambda args: _one(*args), work)):
            print(number, name, status, flush=True)


def normal_file(path):
    """A callgrind file name as a table file name."""
    path = re.sub(r'^(\./)+', '', os.path.normpath(path))
    match = re.search(r'(?:^|/)lvgl(?:__lvgl|-patched-[0-9a-f]+)?/src/(.*)$', path)
    if match:
        return 'lvgl/' + match.group(1)
    match = re.search(r'(?:^|/)(lumilang/(?:engine|include|ports)/.*)$', path)
    return match.group(1) if match else path


class Ranges:
    """Find the table row whose source range holds a (file, line)."""

    def __init__(self, rows):
        self.by_file = collections.defaultdict(list)
        for row in rows:
            self.by_file[row['file']].append((row['line'], row['end'], row['id']))
        for spans in self.by_file.values():
            spans.sort()

    def find(self, file, line):
        spans = self.by_file.get(file, [])
        index = bisect.bisect_right(spans, (line, 10 ** 9, '')) - 1
        for candidate in (index, index - 1):
            if candidate >= 0 and spans[candidate][0] <= line <= spans[candidate][1]:
                return spans[candidate][2]
        return None


def _per_function(ranges, lines, unmapped):
    found = collections.Counter()
    for file, counts in lines.items():
        name = normal_file(file)
        for line, count in counts.items():
            row = ranges.find(name, int(line))
            if row:
                found[row] += count
            else:
                unmapped[name] += count
    return found


def map_rows(run, rows, rows_directory):
    """Per-document rows -> fn_ir.json (per function: Ir summed, documents running it, top five) and the per-document TSV."""
    ranges, names = Ranges(rows), {row['id']: row['name'] for row in rows}
    summed = collections.defaultdict(lambda: [0, 0, []])
    unmapped, documents, whole = collections.Counter(), [], 0
    with gzip.open(os.path.join(run, 'per_document_function_ir.tsv.gz'), 'wt') as out:
        out.write('doc\tstatus\tpatch\tfunction_id\tname\tself_ir\n')
        for name in sorted(os.listdir(rows_directory)):
            with gzip.open(os.path.join(rows_directory, name), 'rt') as source:
                document = json.load(source)
            found = _per_function(ranges, document['lines'], unmapped)
            whole += document['total_ir']
            documents.append(dict(doc=document['doc'], status=document['status'], patch=document['patch'],
                                  total_ir=document['total_ir'], lumilang_lvgl_ir=sum(found.values())))
            for row, count in found.items():
                out.write(f"{document['doc']}\t{document['status']}\t{document['patch'] or '-'}\t{row}\t{names[row]}\t{count}\n")
                entry = summed[row]
                entry[0] += count
                entry[1] += 1
                entry[2].append((count, document['doc']))
    functions = {row: dict(ir=ir, docs=count, top=[[doc, each] for each, doc in sorted(top, reverse=True)[:5]])
                 for row, (ir, count, top) in summed.items()}
    mapped = sum(document['lumilang_lvgl_ir'] for document in documents)
    with open(os.path.join(run, 'fn_ir.json'), 'w') as out:
        json.dump(dict(functions=functions, documents=documents, total_ir=whole, mapped_ir=mapped,
                       unmapped=unmapped.most_common(30)), out)
    return len(documents), whole, mapped, sum(unmapped.values())
