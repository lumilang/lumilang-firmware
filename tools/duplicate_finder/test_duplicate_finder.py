#!/usr/bin/env python3
"""tools/duplicate_finder on a fixture tree: functions, DWARF join, tag carry-over, prompts, Ir mapping, idioms, candidates. @req MEA-15"""
import contextlib
import gzip
import io
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import callgrind  # noqa: E402
import duplicate_finder  # noqa: E402

FAILS = []

SHAPES = r'''#define WIDE(x) { for (;;) {} }
struct pair { int first; int second; };
static const int TABLE[] = { 1, 2 };
/* a comment with { braces } */
static int __attribute__((noinline)) clamp_one(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static const char *label(void)
{
    return "{ not a body }";
}

int clamp_caller(int value)
{
    return clamp_one(value, 0, 10);
}
'''
PAINT = r'''static int clamp_two(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static int opacity_of(int percent)
{
    return (percent * 255 + 50) / 100;
}
'''
LVGL = r'''int lv_thing(int a)
{
    return a + 1;
}

int lv_unused(int a)
{
    return a - 1;
}
'''
DWARF = dict(
    concrete=[dict(name='clamp_one', file='/w/df/lumilang/engine/shapes.inc', line=5, bytes=40, addr=1, cu='lumilang.c'),
              dict(name='clamp_caller', file='/w/df/lumilang/engine/shapes.inc', line=15, bytes=12, addr=2, cu='lumilang.c'),
              dict(name='lv_thing', file='/w/lvgl-patched-0a1b/src/misc/lv_thing.c', line=1, bytes=8, addr=3, cu='lv')],
    inlined=[dict(name='clamp_two', file='/w/df/lumilang/engine/paint.inc', line=1, bytes=30, caller='paint_all', cu='f'),
             dict(name='opacity_of', file='/w/df/lumilang/engine/paint.inc', line=6, bytes=14, caller='paint_all', cu='f'),
             dict(name='opacity_of', file='/w/df/lumilang/engine/paint.inc', line=6, bytes=10, caller='glow', cu='f')])
CALLGRIND = '''version: 1
events: Ir
fl=(1) /w/df/lumilang/engine/shapes.inc
fn=(1) clamp_one
7 10
+7 5
cfl=(2) /w/lvgl__lvgl/src/misc/lv_thing.c
cfn=(2) lv_thing
calls=1 0
3 100
fl=(2)
fn=(2)
3 7
'''


def expect(what, got, want):
    if got != want:
        FAILS.append(f'{what}: got {got!r}, want {want!r}')


def step(*words):
    with contextlib.redirect_stdout(io.StringIO()) as printed:
        duplicate_finder.main(list(words))
    return printed.getvalue()


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w') as out:
        out.write(text)


def fixture(run):
    write(f'{run}/src/lumilang/engine/shapes.inc', SHAPES)
    write(f'{run}/src/lumilang/engine/paint.inc', PAINT)
    write(f'{run}/src/lvgl/src/misc/lv_thing.c', LVGL)
    write(f'{run}/dwarf.json', json.dumps(DWARF))


def rows_by_name(run):
    with open(f'{run}/table.json') as source:
        return {row['name']: row for row in json.load(source)}


def tag_rows(run, rows):
    jobs = {'clamp_one': 'clamp_snap\t-\tvalue, low, high\tvalue\tclamp a value between a low and a high bound',
            'clamp_two': 'clamp_snap\t-\tvalue, low, high\tvalue\tclamp a value between a low and a high bound',
            'clamp_caller': 'clamp_snap\t-\tvalue, low, high\tvalue\tclamp a value between a low and a high bound',
            'opacity_of': 'opacity_round\t-\tpercent\topacity\tscale a percent to an opacity with rounding',
            'lv_thing': 'not_a_tag\t-\tnumber\tnumber\tadd one'}
    write(f'{run}/out/tag00.tsv', ''.join(f"{rows[name]['id']}\t{job}\n" for name, job in jobs.items()))


def test_table(run):
    step('functions', run)
    rows = rows_by_name(run) if step('table', run) else {}
    expect('functions found', sorted(rows), ['clamp_caller', 'clamp_one', 'clamp_two', 'label', 'lv_thing', 'opacity_of'])
    expect('a noinline head is a function', (rows['clamp_one']['line'], rows['clamp_one']['end']), (5, 8))
    expect('linked states', [rows[name]['linked'] for name in ('clamp_one', 'opacity_of', 'label', 'lv_thing')],
           ['symbol', 'inlined', 'not_built', 'symbol'])
    expect('inline bytes summed over copies', (rows['opacity_of']['bytes_inl'], rows['opacity_of']['inl_copies']), (24, 2))
    expect('the twins hash alike', rows['clamp_one']['hash'], rows['clamp_two']['hash'])
    return rows


def test_prompts(run, rows):
    step('prompts', run, 'tag')
    with open(f'{run}/prompts/tag00.txt') as source:
        batch = source.read()
    expect('built rows only in a tag batch', ('clamp_two' in batch, 'label' in batch, 'lv_unused' in batch), (True, False, False))
    with open(f'{run}/prompts/TAG.txt') as source:
        prompt = source.read()
    expect('the prompt names the run and the tags', ('{run}' in prompt, 'clamp_snap:' in prompt), (False, True))
    step('prompts', run, 'idiom')
    with open(f'{run}/scan/lvgl__misc__lv_thing.c.txt') as source:
        expect('LVGL scan keeps built lines only', source.read(), '# lvgl/misc/lv_thing.c\n1|int lv_thing(int a)\n2|{\n'
               '3|    return a + 1;\n4|}\n')
    with open(f'{run}/prompts/idiom_batches.txt') as source:
        expect('one LumiLang and one LVGL batch', [line.split('\t')[0] for line in source], ['I00', 'L00'])


def test_measure(run, rows):
    path = f'{run}/one.out'
    write(path, CALLGRIND)
    lines, total, symbols = callgrind.parse(path)
    expect('self Ir per line, call cost skipped', (lines['/w/df/lumilang/engine/shapes.inc'], total), ({7: 10, 14: 5}, 22))
    expect('self Ir per symbol', symbols, {'clamp_one': 15, 'lv_thing': 7})
    row = dict(doc='EMPTY', status='ok', patch=None, total_ir=total,
               lines={file: {str(line): count for line, count in counts.items()} for file, counts in lines.items()})
    os.makedirs(f'{run}/callgrind/rows')
    with gzip.open(f'{run}/callgrind/rows/0000.json.gz', 'wt') as out:
        json.dump(row, out)
    step('irmap', run)
    with open(f'{run}/fn_ir.json') as source:
        measured = json.load(source)['functions']
    expect('a line maps into the function that holds it', measured[rows['clamp_one']['id']]['ir'], 10)
    expect('Ir of a patched LVGL file maps to LVGL', measured[rows['lv_thing']['id']]['ir'], 7)
    expect('a line outside every function maps nowhere', len(measured), 2)


def test_idioms(run, rows):
    write(f'{run}/out/idiom_I00.tsv', 'opa_scale\tpaint.inc:8\topacity_of\t(a * 255 + 50) / 100\t-\n')
    step('idioms', run)
    with open(f'{run}/raw/idiom_sites.tsv') as source:
        sites = {(fields[0], fields[1]): fields[4] for fields in (line.split('\t') for line in source)}
    expect('a bare file name resolves; found by Haiku and the grep list', sites.get(('opa_scale', 'lumilang/engine/paint.inc:8')), 'both')
    with open(f'{run}/raw/idiom_clusters.txt') as source:
        expect('the clamp shape clusters over two functions', '[2 sites, 2 fns]' in source.read(), True)


def test_join_and_candidates(run, rows):
    tag_rows(run, rows)
    vocabulary = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'vocabulary.tsv')
    step('join', run, '--vocabulary', vocabulary)
    with open(f'{run}/TABLE.tsv') as source:
        table = {fields[5]: fields for fields in (line.rstrip('\n').split('\t') for line in source)}
    expect('a tag outside the vocabulary is refused', (table['clamp_one'][-1], table['lv_thing'][-1]), ('1', '0'))
    expect('Ir joined', table['clamp_one'][21], '10')
    step('candidates', run)
    with open(f'{run}/raw/cand_twins.txt') as source:
        expect('exact body twins', ('clamp_one' in source.read()), True)
    with open(f'{run}/raw/cand_jobs.txt') as source:
        pairs = source.read()
    expect('two copies pair by job text', 'clamp_one' in pairs and 'clamp_two' in pairs, True)
    lines = pairs.splitlines()
    blocks = [' '.join(lines[start:start + 3]) for start in range(0, len(lines), 3)]
    expect('a wrapper never pairs with what it wraps', any('clamp_caller' in block and 'clamp_one ' in block for block in blocks), False)


def test_carry(run):
    later = run + '-later'
    fixture(later)
    write(f'{later}/src/lumilang/engine/paint.inc', PAINT.replace('/ 100', '/ 100 + 0'))
    step('functions', later)
    printed = step('table', later, '--previous', f'{run}/TABLE.tsv')
    rows = rows_by_name(later)
    expect('unchanged bodies keep their tags', sorted(name for name, row in rows.items() if row['carried']),
           ['clamp_caller', 'clamp_one', 'clamp_two'])
    expect('the count is printed', 'tags carried 3' in printed, True)
    step('prompts', later, 'tag')
    with open(f'{later}/prompts/tag00.txt') as source:
        expect('only the changed and untagged go to Haiku', source.read().count('=== '), 2)


def test_help():
    with contextlib.redirect_stdout(io.StringIO()) as printed:
        try:
            duplicate_finder.main(['--help'])
        except SystemExit as stop:
            expect('--help exits 0', stop.code, 0)
    expect('--help names every step', all(word in printed.getvalue() for word in ('source', 'candidates', 'irmap')), True)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as scratch:
        run = os.path.join(scratch, 'run')
        fixture(run)
        table_rows = test_table(run)
        test_prompts(run, table_rows)
        test_measure(run, table_rows)
        test_idioms(run, table_rows)
        test_join_and_candidates(run, table_rows)
        test_carry(run)
    test_help()
    for failure in FAILS:
        print('FAIL', failure)
    print('test_duplicate_finder:', 'FAILED' if FAILS else 'ok')
    sys.exit(1 if FAILS else 0)
