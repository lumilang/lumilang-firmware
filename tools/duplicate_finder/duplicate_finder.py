#!/usr/bin/env python3
"""duplicate_finder - find code that does the same job twice, from a table of every LumiLang and linked LVGL function.

    duplicate_finder.py source RUN --commit REF --lvgl DIR [--lvgl-patched DIR]   copy the source of one commit into RUN/src
    duplicate_finder.py functions RUN              every function of RUN/src -> functions.jsonl
    duplicate_finder.py dwarf RUN --elf panel.elf  out-of-line and inline copies -> dwarf.json (ESP-IDF's python: pyelftools)
    duplicate_finder.py table RUN [--previous OLD/TABLE.tsv]     join source and DWARF -> table.json, carry unchanged tags
    duplicate_finder.py prompts RUN vocab|tag|idiom              Haiku batch files and filled prompts under prompts/, scan/
    duplicate_finder.py callgrind RUN --tree TREE [--jobs 4]     host callgrind of every corpus document -> callgrind/rows
    duplicate_finder.py irmap RUN                  per-line Ir -> per function: fn_ir.json, per_document_function_ir.tsv.gz
    duplicate_finder.py idioms RUN                 grep list over scan/, merged with Haiku's out/idiom_*.tsv -> raw/
    duplicate_finder.py join RUN                   table.json + out/tag*.tsv + fn_ir.json -> TABLE.tsv
    duplicate_finder.py candidates RUN             candidate lists -> raw/cand_*.txt
    duplicate_finder.py show RUN NAME|ID...        a function's comment-free code with its bytes and Ir

RUN is the run's data directory, ~/research/duplicate-finder/<date>-<commit>/; nothing in it is committed.
The procedure, the model split and what it cannot see: .claude/skills/duplicate-finder/SKILL.md. @req MEA-15
"""
import argparse
import json
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import callgrind  # noqa: E402
import candidates  # noqa: E402
import functions  # noqa: E402
import idioms  # noqa: E402
import prompts  # noqa: E402
import function_table as table  # noqa: E402

VOCABULARY = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'vocabulary.tsv')
LUMILANG_PATHS = ('lumilang/engine', 'lumilang/include', 'lumilang/ports/esp-idf')


def _vocabulary(run, given):
    path = given or (os.path.join(run, 'vocabulary.tsv') if os.path.exists(os.path.join(run, 'vocabulary.tsv')) else VOCABULARY)
    return table.read_vocabulary(path)


def source(options):
    """git archive of the LumiLang paths at one commit, plus the LVGL source the image compiled."""
    target = os.path.join(options.run, 'src')
    os.makedirs(target, exist_ok=True)
    archive = subprocess.run(['git', '-C', options.repo, 'archive', options.commit, *LUMILANG_PATHS],
                             check=True, capture_output=True).stdout
    subprocess.run(['tar', '-x', '-C', target], input=archive, check=True)
    lvgl = os.path.join(target, 'lvgl', 'src')
    shutil.copytree(options.lvgl, lvgl, dirs_exist_ok=True)
    if options.lvgl_patched:
        shutil.copytree(options.lvgl_patched, lvgl, dirs_exist_ok=True)
    commit = subprocess.run(['git', '-C', options.repo, 'rev-parse', options.commit], check=True,
                            capture_output=True, text=True).stdout.strip()
    with open(os.path.join(options.run, 'COMMIT'), 'w') as out:
        out.write(commit + '\n')
    print('source of', commit, 'in', target)


def list_functions(options):
    print(functions.write_functions(options.run), 'functions')


def dwarf(options):
    import dwarf as reader
    concrete, inlined = reader.read(options.elf, os.path.join(options.run, 'dwarf.json'))
    print(concrete, 'out-of-line functions,', inlined, 'inline copies')


def build_table(options):
    vocabulary = _vocabulary(options.run, options.vocabulary)
    kept = os.path.join(options.run, 'vocabulary.tsv')
    if not os.path.exists(kept):
        shutil.copyfile(options.vocabulary or VOCABULARY, kept)
    counts, carried = table.build(options.run, options.previous, vocabulary)
    print(sum(counts.values()), 'rows', sorted(counts.items()), 'tags carried', carried)


def make_prompts(options):
    rows, run = table.load(options.run), options.run
    if options.kind == 'vocab':
        print(prompts.vocabulary_sample(run, rows, options.count, options.batches, options.seed), 'vocab batches')
    elif options.kind == 'tag':
        batches, todo = prompts.tag_batches(run, rows, _vocabulary(run, options.vocabulary), options.size)
        print(batches, 'tag batches for', todo, 'functions')
    else:
        files, batches = prompts.scan_files(run, rows, options.batch_bytes)
        print(files, 'scan files in', batches, 'batches')


def run_callgrind(options):
    callgrind.run_corpus(options.tree, os.path.join(options.run, 'callgrind'), options.jobs, options.only,
                         not options.no_build)


def map_instructions(options):
    documents, whole, mapped, unmapped = callgrind.map_rows(options.run, table.load(options.run),
                                                            os.path.join(options.run, 'callgrind', 'rows'))
    print(f'{documents} documents; whole-process Ir {whole:,}; in table functions {mapped:,}; '
          f'in LumiLang or LVGL files outside any row {unmapped:,}')


def find_idioms(options):
    rows = table.load(options.run)
    print('grep', sorted(idioms.pattern_sites(options.run, rows).items()))
    print('sites by finder', dict(idioms.merge(options.run, rows)))


def join(options):
    print(sorted(table.join(options.run, _vocabulary(options.run, options.vocabulary)).items()))


def list_candidates(options):
    for name, count in candidates.write_all(options.run).items():
        print(f'raw/{name}: {count} entries')


def show(options):
    measured = {}
    if os.path.exists(os.path.join(options.run, 'fn_ir.json')):
        with open(os.path.join(options.run, 'fn_ir.json')) as source:
            measured = json.load(source)['functions']
    for row in table.load(options.run):
        if row['id'] in options.names or row['name'] in options.names:
            entry = measured.get(row['id'], {})
            print(f"===== {row['id']} {row['name']} {row['file']}:{row['line']} {row['linked']} own={row['bytes_own']} "
                  f"inl={row['bytes_inl']}x{row['inl_copies']} Ir={entry.get('ir', 0):,} docs={entry.get('docs', 0)} "
                  f"callers={row['inl_callers']}")
            print(functions.snippet(options.run, row, 60))


def parser():
    top = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    steps = top.add_subparsers(dest='step', required=True)

    def step(name, function, text):
        command = steps.add_parser(name, help=text, description=text)
        command.add_argument('run', help='the run directory, ~/research/duplicate-finder/<date>-<commit>/')
        command.set_defaults(function=function)
        return command
    command = step('source', source, 'copy the LumiLang source of one commit and the LVGL the image compiled into RUN/src')
    command.add_argument('--commit', required=True)
    command.add_argument('--repo', default='.')
    command.add_argument('--lvgl', required=True, help="LVGL's src/ as the build used it (managed component)")
    command.add_argument('--lvgl-patched', help='the patched LVGL src/ the build compiled over it')
    step('functions', list_functions, 'list every function of RUN/src')
    step('dwarf', dwarf, 'read the image DWARF (needs pyelftools)').add_argument('--elf', required=True)
    command = step('table', build_table, 'join source rows to the image DWARF; carry tags of unchanged bodies')
    command.add_argument('--previous', help="an earlier run's TABLE.tsv, whose tags carry over by body hash")
    command.add_argument('--vocabulary', help='TAG<TAB>FAMILY<TAB>meaning file (default: the committed one)')
    command = step('prompts', make_prompts, 'write Haiku batch files and the filled prompt')
    command.add_argument('kind', choices=('vocab', 'tag', 'idiom'))
    command.add_argument('--count', type=int, default=160, help='vocab: functions in the free-description sample')
    command.add_argument('--batches', type=int, default=2, help='vocab: batches the sample is split into')
    command.add_argument('--seed', type=int, default=4463)
    command.add_argument('--size', type=int, default=110, help='tag: functions per batch')
    command.add_argument('--batch-bytes', type=int, default=150000, help='idiom: code text per batch')
    command.add_argument('--vocabulary')
    command = step('callgrind', run_callgrind, 'host callgrind of every corpus document with lvbase flags')
    command.add_argument('--tree', required=True, help='a checkout of the same commit (a lab clone)')
    command.add_argument('--jobs', type=int, default=4)
    command.add_argument('--only', type=int, default=0, help='the first N documents only')
    command.add_argument('--no-build', action='store_true')
    step('irmap', map_instructions, 'map per-line Ir to table functions')
    step('idioms', find_idioms, 'grep list over scan/ and merge with Haiku rows')
    step('join', join, 'write TABLE.tsv').add_argument('--vocabulary')
    step('candidates', list_candidates, 'write the candidate lists')
    step('show', show, 'print functions with bytes and Ir').add_argument('names', nargs='+')
    return top


def main(argv=None):
    options = parser().parse_args(argv)
    options.function(options)


if __name__ == '__main__':
    main()
