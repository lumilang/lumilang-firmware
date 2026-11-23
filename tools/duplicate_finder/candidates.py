"""Candidate lists from TABLE.tsv, for a reader to verify: none of them is a finding until its code is read.

bytes = own code + inline copies in the image (an inline copy's bytes hold what is inlined into it, so a sum over
nested members counts some bytes twice: for ranking only). Ir = host self Ir summed over the corpus run.
Pairs where one function reaches the other within two call levels are wrapper layers and are dropped.
"""
import collections
import itertools
import math
import os
import re

import functions
import function_table as table

SKIP_TAGS = {'other', 'accessor_trivial', 'init_deinit', 'debug_dump', 'error_report'}
STOP_WORDS = set('a an the of to and or in on for by its it is from with into as at one each node record value none '
                 'bool int'.split())
TOKEN_KEYWORDS = set('if else for while return int32_t uint32_t int uint8_t uint16_t int16_t int8_t bool static void '
                     'const unsigned break continue switch case sizeof lv_opa_t lv_area_t true false NULL float '
                     'default do goto size_t char'.split())
BOILERPLATE = re.compile(r'(_dsc_init|^lv_draw_task_get_\w+_dsc)$')


def _words(text):
    return [word for word in re.findall(r'[a-z0-9]+', text.lower()) if word not in STOP_WORDS]


def load(run):
    """Tagged rows with code in the image, each with bytes, Ir, input/output words and a TF-IDF job vector."""
    rows = [row for row in table.read_rows(os.path.join(run, 'TABLE.tsv'))
            if row['tag_ok'] == '1' and row['linked'] != 'not_built']
    for row in rows:
        row['bytes'] = int(row['bytes_own']) + int(row['bytes_inlined'])
        row['ir'] = int(row['host_ir_sum'])
        row['io'] = set(_words(row['inputs'] + ' ' + row['outputs']))
        row['words'] = _words(row['job'] + ' ' + row['inputs'] + ' ' + row['outputs'])
        for key in ('line', 'end', 'loc'):
            row[key] = int(row[key])
    frequency = collections.Counter(word for row in rows for word in set(row['words']))
    for row in rows:
        counts = collections.Counter(row['words'])
        vector = {word: count / len(row['words']) * math.log(len(rows) / frequency[word]) for word, count in counts.items()}
        norm = math.sqrt(sum(value * value for value in vector.values())) or 1
        row['vector'] = {word: value / norm for word, value in vector.items()}
    return rows


def cosine(first, second):
    small, large = sorted((first['vector'], second['vector']), key=len)
    return sum(value * large.get(word, 0) for word, value in small.items())


class Calls:
    """Who calls whom by name, from the table's callees column."""

    def __init__(self, rows):
        self.callees = collections.defaultdict(set)
        for row in rows:
            self.callees[row['name']] |= set(row['callees'].split())

    def reach(self, name, depth=2):
        seen, frontier = set(), {name}
        for _ in range(depth):
            frontier = set().union(*(self.callees.get(each, set()) for each in frontier)) - seen
            seen |= frontier
        return seen

    def layered(self, first, second):
        """One reaches the other within two levels: a wrapper, not a second copy."""
        return second['name'] in self.reach(first['name']) or first['name'] in self.reach(second['name'])

    def leaves(self, row):
        """Callees that call nothing in the table: the work a function hands down."""
        return {name for name in row['callees'].split() if not self.callees.get(name)}


def line(row):
    return (f"   {row['id']} {row['name']} {row['file'].replace('lumilang/engine/', '')}:{row['line']} {row['linked']} "
            f"B={row['bytes']} Ir={row['ir']:,} docs={row['host_docs_executing']} [{row['tag1']}/{row['tag2']}] "
            f":: {row['job'][:90]}")


def _groups(rows, key):
    groups = collections.defaultdict(list)
    for row in rows:
        if row['loc'] >= 3:
            for name in key(row):
                groups[name].append(row)
    return groups


def tag_groups(rows):
    """Plain tag groups, ranked by the bytes of all but the largest member."""
    groups = _groups(rows, lambda row: {row['tag1'], row['tag2']} - SKIP_TAGS - {'', '-'})
    ranked = sorted(((sum(row['bytes'] for row in sorted(group, key=lambda row: -row['bytes'])[1:]), tag, group)
                     for tag, group in groups.items() if len(group) >= 2), key=lambda item: -item[0])
    for smaller, tag, group in ranked:
        yield f"## {tag} n={len(group)} files={len({row['file'] for row in group})} bytes_smaller_copies={smaller}\n"
        yield from (line(row) + '\n' for row in sorted(group, key=lambda row: -row['bytes']))


def family_groups(rows):
    groups = _groups(rows, lambda row: {row['family1'], row['family2']} - {'', '-', 'generic'})
    for family, group in sorted(groups.items(), key=lambda item: -len(item[1])):
        yield (f"## family {family} n={len(group)} tags={len({row['tag1'] for row in group})} "
               f"files={len({row['file'] for row in group})}\n")
        yield from (line(row) + '\n' for row in sorted(group, key=lambda row: (row['tag1'], -row['bytes'])))


def _overlap(first, second):
    union = first | second
    return len(first & second) / len(union) if union else 0


def _split(group):
    """Greedy clusters, largest first: a row joins the first cluster it shares input/output words and job text with."""
    clusters = []
    for row in sorted(group, key=lambda row: -row['bytes']):
        home = next((cluster for cluster in clusters
                     if max(_overlap(row['io'], other['io']) for other in cluster) >= 0.34
                     and max(cosine(row, other) for other in cluster) >= 0.25), None)
        if home is None:
            clusters.append([row])
        else:
            home.append(row)
    return [cluster for cluster in clusters if len(cluster) >= 2]


def sub_clusters(rows):
    """Tag groups split by input/output words; a second list only, since it splits real groups too finely."""
    ranked = [(sum(row['bytes'] for row in cluster[1:]), tag, cluster)
              for tag, group in _groups(rows, lambda row: {row['tag1'], row['tag2']} - SKIP_TAGS - {'', '-'}).items()
              for cluster in _split(group)]
    for smaller, tag, cluster in sorted(ranked, key=lambda item: -item[0]):
        yield (f"## {tag} (sub-cluster) n={len(cluster)} files={len({row['file'] for row in cluster})} "
               f"bytes_smaller_copies={smaller} ir_sum={sum(row['ir'] for row in cluster):,}\n")
        yield from (line(row) + '\n' for row in cluster[:14])


def _pairs(rows, calls, keep, threshold):
    found = []
    for first, second in itertools.combinations(rows, 2):
        if first['name'] != second['name'] and keep(first, second) and not calls.layered(first, second):
            similarity = cosine(first, second)
            if similarity >= threshold:
                found.append((similarity, first, second))
    return sorted(found, key=lambda item: -(item[0] * 1000 + min(item[1]['bytes'], item[2]['bytes'])))


def job_pairs(rows, calls):
    """Job-text pairs in one family (TF-IDF cosine >= 0.5 over job, inputs and outputs)."""
    usable = [row for row in rows if row['tag1'] not in SKIP_TAGS and row['loc'] >= 3]
    for similarity, first, second in _pairs(usable, calls, lambda first, second: first['family1'] == second['family1'], 0.5):
        yield f"{similarity:.2f} min_bytes={min(first['bytes'], second['bytes'])}\n{line(first)}\n{line(second)}\n"


def lumilang_lvgl_pairs(rows, calls):
    """LumiLang code doing what linked LVGL code does: a shared tag and job cosine >= 0.35."""
    usable = [row for row in rows if row['tag1'] not in SKIP_TAGS]

    def across(first, second):
        tags = ({first['tag1'], first['tag2']} & {second['tag1'], second['tag2']}) - {'-'}
        return first['source'] != second['source'] and bool(tags)
    for similarity, first, second in _pairs(usable, calls, across, 0.35):
        yield f"{similarity:.2f}\n{line(first)}\n{line(second)}\n"


def shared_leaves(rows, calls):
    """Pairs in different files that hand the same work down: leaf callees Jaccard >= 0.6 over 3 or more."""
    usable = [(row, calls.leaves(row)) for row in rows if row['loc'] >= 5]
    found = []
    for (first, first_leaves), (second, second_leaves) in itertools.combinations(usable, 2):
        if first['file'] == second['file'] or len(first_leaves & second_leaves) < 3:
            continue
        if _overlap(first_leaves, second_leaves) >= 0.6 and not calls.layered(first, second):
            found.append((_overlap(first_leaves, second_leaves), first, second, first_leaves & second_leaves))
    for overlap, first, second, shared in sorted(found, key=lambda item: -item[0]):
        yield f"{overlap:.2f} shared={' '.join(sorted(shared))[:120]}\n{line(first)}\n{line(second)}\n"


def _tokens(text):
    tokens = re.findall(r'[A-Za-z_]\w*|\d+|[^\s\w]', text)
    return ['I' if re.match(r'[A-Za-z_]', token) and token not in TOKEN_KEYWORDS else token for token in tokens]


def _shingles(run, rows):
    shingles = {}
    for row in rows:
        if row['loc'] < 5 or BOILERPLATE.search(row['name']):
            continue
        tokens = _tokens(functions.snippet(run, row, 400))
        found = {hash(tuple(tokens[start:start + 6])) for start in range(len(tokens) - 5)}
        if len(found) >= 15:
            shingles[row['id']] = found
    return shingles


def near_twins(run, rows):
    """Token-shingle near twins (identifiers blanked, 6-token shingles, shared / smaller >= 0.5)."""
    shingles, by_id = _shingles(run, rows), {row['id']: row for row in rows}
    holders = collections.defaultdict(list)
    for key, found in shingles.items():
        for shingle in found:
            holders[shingle].append(key)
    shared = collections.Counter()
    for keys in holders.values():
        if 2 <= len(keys) <= 40:  # a shingle in more than 40 functions is boilerplate
            shared.update(itertools.combinations(sorted(keys), 2))
    pairs = []
    for (first, second), count in shared.items():
        one, two = by_id[first], by_id[second]
        similarity = count / min(len(shingles[first]), len(shingles[second]))
        if one['body_hash'] != two['body_hash'] and one['name'] != two['name'] and similarity >= 0.5:
            pairs.append((similarity, one, two))
    for similarity, one, two in sorted(pairs, key=lambda item: -item[0]):
        yield f"{similarity:.2f}\n{line(one)}\n{line(two)}\n"


def exact_twins(rows):
    groups = collections.defaultdict(list)
    for row in rows:
        if row['loc'] >= 3:
            groups[row['body_hash']].append(row)
    for group in groups.values():
        if len({(row['file'], row['name']) for row in group}) > 1:
            yield ' | '.join(f"{row['id']} {row['name']}({row['file']}:{row['line']},{row['linked']},{row['bytes']}B)"
                             for row in group) + '\n'


def write_all(run):
    """Every candidate list into raw/; returns lines written per list."""
    rows = load(run)
    calls = Calls(rows)
    lists = {'cand_taggroups.txt': tag_groups(rows), 'cand_families.txt': family_groups(rows),
             'cand_subclusters.txt': sub_clusters(rows), 'cand_jobs.txt': job_pairs(rows, calls),
             'cand_lumilang_lvgl.txt': lumilang_lvgl_pairs(rows, calls), 'cand_leaves.txt': shared_leaves(rows, calls),
             'cand_twins.txt': exact_twins(rows), 'cand_shingle.txt': near_twins(run, rows)}
    os.makedirs(os.path.join(run, 'raw'), exist_ok=True)
    counts = {}
    for name, lines in lists.items():
        with open(os.path.join(run, 'raw', name), 'w') as out:
            text = list(lines)
            out.writelines(text)
            counts[name] = len(text)
    return counts
