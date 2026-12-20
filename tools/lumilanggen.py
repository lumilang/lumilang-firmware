#!/usr/bin/env python3
"""Generate lumilang's key table and value scanners from @lumilang/check's
`names.json` and `lumilang.schema.json`.

`names.json` is the one list of words the format defines, and their ids follow
its order; the schema must name exactly those words, and says which key admits
which values and which node kind reads which key. This writes, into
`lumilang/engine/generated/`:

    lumilang_ids.h         the key ids (LUMIK_*), value ids (LUMIVV_*), the pattern
                        classes, and the counts a test can assert against
    lumilang_words.c       ONE sorted table over every word the schema names,
                        property names and closed values alike, searched by
                        binary search over a span (no NUL)
    lumilang_value.c       the unit-suffix table and its fixed walker
    lumilang_tables.h      which node kinds read a key (KNOWN_KINDS)
                        and a class's layout keys (CLASS_IDX1); lumilang.c only

**Output is committed, not built.** A build that regenerated these would make
the schema a build dependency of the firmware. Instead `--check` re-runs the
generator and diffs, so CI can fail a schema change that was not regenerated.

ONE TABLE, TWO ID COLUMNS, AND WHY

Keys and values are one sorted table, not two. Words that are both - the
transitionable paint keys, `scroll`, `wrap`, `clip` and the six size-class
names - would otherwise be carried twice. One row says what a word means as a key and what it
means as a value; `lumilang_key_id()` reads one column and `lumilang_value_id()` the
other. A sorted table costs less flash than a perfect hash's padded slot table;
a lookup searches only the words of the span's own length, about five.

WHAT IS **NOT** GENERATED, AND WHY

The schema's six `pattern` regexes are NOT compiled into an automaton. A
generated DFA that kept `#aabbcc` separable from `fill` at every state came to
114,065 bytes of committed C - 597 states, 4,158 case arms - which is
code-driven and so lands in `.text`, for a stage that is 2.08% of a build. It
also spent that on a hex-colour syntax **no shipped document uses**: zero
across every `*.lumi.json`; the only hex in the tree is `lumilang/theme.json`,
which is not a lumilang document.

GENERATED DATA, FIXED TEMPLATE - THE DISTINCTION THAT DECIDES THE SHAPE

Everything this file emits is a TABLE plus a small fixed lookup, never a
generated PROGRAM (re2c's shape, cut for the size above):

  - the SUFFIX TABLE below is derived from the schema's own regexes -
    `$defs/size` and `$defs/length` - by reading each pattern's trailing
    literal run, whether it admits a fraction, and what range its leading
    alternation accepts;
  - the WALKER that uses it is a fixed template, byte-identical for every
    schema this is ever pointed at: read the integer, take the longest
    matching suffix, reject anything left over.

Nothing is authored per-format. Two things follow, and both are the point:

  1. **Adding a unit to the schema adds it to the firmware.** No code is
     written and there is no second place to update.
  2. **Drift fails loudly.** Change `$defs/length` without re-running the
     generator and a document using the new unit stops decoding, so the
     structural-identity check against cJSON goes red. `--check` and
     the engine's `host/test/test_luminode.py` already guard the tables; this puts the decoder inside
     the same guard.

Three of the six patterns - `name`, `scoped_name`, `motion.kind` - carry no
data at all: the value is free text and the span IS the value. They get no
recogniser, because whether a name is well-formed is a validation question and
`lumilangcheck` owns it.

A pattern this generator does not recognise is a hard error rather than a
silent omission - see PATTERN_CLASS - so the schema cannot grow a value syntax
the parser quietly reads as free text.
"""
import json, sys, re, collections, subprocess, argparse, pathlib, fnmatch

# The schema's `pattern` regexes and what each MEANS to the parser. A pattern not
# in here stops the generator: otherwise a new value syntax is read as free text.
#
#   LUMIC_PCT / LUMIC_MM  carry a number and a unit; luminode.c decodes them
#   LUMIC_HEX          carries a colour; luminode.c decodes it, on a miss only
#   LUMIC_NAME         carries nothing - the span IS the value, and whether it is a
#                   well-formed name is lumilangcheck's question, so no recogniser
PATTERN_CLASS = {
    r"^(100|[1-9]?[0-9])(\.[0-9]{1,2})?%$": "LUMIC_PCT",
    r"^(100|[1-9][0-9]?)%$":   "LUMIC_PCT",   # a whole percentage 1-100 (a `limit`): LUMIC_PCT reads it, the checker holds the range
    r"^[0-9]+(\.[0-9]+)?mm$":      "LUMIC_MM",
    r"^#[0-9a-fA-F]{6}$":          "LUMIC_HEX",
    r"^[a-z][a-z0-9_.]{0,31}$":    "LUMIC_NAME",
    r"^\.?[a-z][a-z0-9_.]{0,31}$": "LUMIC_NAME",
    r"^[a-z][a-z0-9_]{0,23}$":     "LUMIC_NAME",
    r"^[a-z0-9][a-z0-9:_.-]{0,63}$": "LUMIC_NAME",   # an icon's name (`icons.pushed`'s keys)
}

# ------------------------------------------------- reading a pattern as data
#
# These are deliberately mechanical: they read facts OFF the regex rather than
# restating them. What a pattern MEANS (PATTERN_CLASS above) is a declaration;
# its suffix, whether it admits a fraction, and what range it accepts are
# derived here, so a schema that changes `14mm` to `14px` needs no edit.

def _group_end(body, start):
    """The index of the `)` that closes the `(` at `start`, or None."""
    depth = 0
    for index in range(start, len(body)):
        if body[index] == "(":
            depth += 1
        elif body[index] == ")":
            depth -= 1
            if depth == 0: return index
    return None


def _atom_at(body, start):
    """The atom at `start` and the index after it, or None for text this does not read."""
    char = body[start]
    if char == "\\":
        return (("lit", body[start + 1]), start + 2) if start + 1 < len(body) else None
    if char == "[":
        close = body.find("]", start + 1)
        return None if close < 0 else (("cls", body[start + 1:close]), close + 1)
    if char == "(":
        close = _group_end(body, start)
        return None if close is None else (("grp", body[start + 1:close]), close + 1)
    if char == "|": return ("alt", "|"), start + 1
    if char in ")?*+{}": return None
    return ("lit", char), start + 1


def _quantifier_at(body, start):
    """The quantifier at `start` ("" for none) and the index after it, or None for an unclosed {."""
    quantifier, index = "", start
    while index < len(body) and body[index] in "?*+":
        quantifier += body[index]; index += 1
    if index < len(body) and body[index] == "{":
        close = body.find("}", index)
        if close < 0: return None
        quantifier += body[index:close + 1]; index = close + 1
    return quantifier, index


def atoms(body):
    """Split a regex body into atoms: a literal, a [class] or a (group), each
    with whatever quantifier follows it. Returns None for anything this does
    not understand, which is how an unreadable pattern becomes a hard error
    rather than a wrong table."""
    found, index = [], 0
    while index < len(body):
        atom = _atom_at(body, index)
        if atom is None: return None
        (kind, text), index = atom
        quantified = _quantifier_at(body, index)
        if quantified is None: return None
        quantifier, index = quantified
        found.append((kind, text, quantifier))
    return found

def trailing_literal(aa):
    """The suffix: the run of unquantified single literals at the end."""
    k = len(aa)
    while k > 0 and aa[k - 1][0] == "lit" and aa[k - 1][2] == "":
        k -= 1
    return "".join(a[1] for a in aa[k:]), aa[:k]

def class_chars(spec):
    """The characters a [...] accepts. Ranges and literals only; a negation or
    an escape returns None, which makes the pattern unreadable rather than
    half-read."""
    if spec.startswith("^") or "\\" in spec: return None
    out, i = [], 0
    while i < len(spec):
        if i + 2 < len(spec) and spec[i + 1] == "-":
            a, b = spec[i], spec[i + 2]
            if ord(b) < ord(a): return None
            out += [chr(c) for c in range(ord(a), ord(b) + 1)]
            i += 3
        else:
            out.append(spec[i]); i += 1
    return out

def language(aa, cap=4096):
    """Every string the atoms accept, or None if that is not a finite set this
    understands. Used only to read a numeric range off an alternation."""
    branches = [[]]
    for kind, text, q in aa:
        if kind == "alt":
            branches.append([]); continue
        branches[-1].append((kind, text, q))
    outs = set()
    def expand(seq, i, acc):
        if len(outs) > cap: return False
        if i == len(seq):
            outs.add(acc); return True
        kind, text, q = seq[i]
        opts = []
        if kind == "lit":  opts = [text]
        elif kind == "cls":
            cc = class_chars(text)
            if cc is None: return False
            opts = cc
        elif kind == "grp":
            sub = atoms(text)
            if sub is None: return False
            lang = language(sub, cap)
            if lang is None: return False
            opts = sorted(lang)
        if q in ("", "?"):
            for o in opts:
                if not expand(seq, i + 1, acc + o): return False
            if q == "?" and not expand(seq, i + 1, acc): return False
            return True
        return False
    for b in branches:
        if not expand(b, 0, ""): return None
    return outs if len(outs) <= cap else None

def dim_facts(pattern):
    """(suffix, admits_a_fraction, lo, hi) for a dimension pattern."""
    body = pattern[1:-1] if pattern.startswith("^") and pattern.endswith("$") \
           else pattern
    aa = atoms(body)
    if aa is None: return None
    suffix, head = trailing_literal(aa)
    frac = any(k == "grp" and "." in t and q == "?" for k, t, q in head)
    numeric = [a for a in head if not (a[0] == "grp" and "." in a[1])]
    lo = hi = 0
    lang = language(numeric)
    if lang and all(x.isdigit() and x for x in lang):
        vals = [int(x) for x in lang]
        lo, hi = min(vals), max(vals)
    return suffix, frac, lo, hi

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCHEMA = ROOT / "lumilang-tools/packages/lumilangcheck" / "lumilang.schema.json"
NAMES = ROOT / "lumilang-tools/packages/lumilangcheck" / "names.json"
KIND_KEYS = ROOT / "lumilang-tools/packages/lumilangcheck" / "kind-keys.json"   # which keys each kind reads (FMT-24)
# kebab-case, the wire spelling; `$` is the
# binding sigil.
WORD = re.compile(r"^(\$|_|[a-z][a-z0-9]*(-[a-z0-9]+)*)$")
OUT = ROOT / "lumilang" / "engine" / "generated"

# ---------------------------------------------------------------- collection
def word_room(words, keys, vals):
    """Key and value ids are uint8_t, a word index is word_int(); past those an id would wrap.
    A refusal, not an assert, so `python3 -O` cannot strip it."""
    if len(words) > 65535 or len(keys) + 2 > 255 or len(vals) + 5 > 255:
        sys.exit("lumilanggen: %d words, %d keys, %d values - the word index, key and value ids "
                 "hold 65535, 253 and 250. Widen them before the format grows." % (len(words), len(keys), len(vals)))


def word_int(words):
    """The narrowest C type that holds the word count, lumilang_word_by_len's last entry."""
    return "uint8_t" if len(words) <= 255 else "uint16_t"


def vocab_room(vocabs):
    """lumilang_voc_masks has one bit per vocabulary, 1..63; past that a word would resolve as free text."""
    if len(vocabs) > 63:
        sys.exit("lumilanggen: %d vocabularies do not fit the 63-bit vocabulary mask. Reuse an "
                 "existing enum, or widen the mask." % len(vocabs))


def mask_room(masks):
    """lumilang_word_voc is one byte a word, an index into the distinct masks; past 256 an index would wrap.
    A refusal, not an assert, so `python3 -O` cannot strip it."""
    if len(masks) > 256:
        sys.exit("lumilanggen: %d distinct vocabulary masks - the one-byte mask index holds 256. "
                 "Widen it before the table grows." % len(masks))


def _resolve_reference(definitions, node, depth=0):
    while isinstance(node, dict) and "$ref" in node and depth < 16:
        target = node["$ref"].split("/")[-1]
        if target not in definitions: return node
        node = definitions[target]; depth += 1
    return node


def _add_vocabulary(definitions, node, vocabulary, depth=0):
    """Add every string a slot may hold (closed values, patterns) to `vocabulary`; a non-string adds nothing."""
    if depth > 8 or not isinstance(node, dict): return
    node = _resolve_reference(definitions, node, depth)
    if not isinstance(node, dict): return
    for alternative in node.get("oneOf", []) + node.get("anyOf", []):
        _add_vocabulary(definitions, alternative, vocabulary, depth + 1)
    for value in node.get("enum", []):
        if isinstance(value, str): vocabulary[0].add(value)
    if isinstance(node.get("const"), str): vocabulary[0].add(node["const"])
    if node.get("type") == "string" and "pattern" in node:
        if node["pattern"] not in vocabulary[1]: vocabulary[1].append(node["pattern"])
    if node.get("type") == "integer": vocabulary[0].add("\0int")


class _SchemaScan:
    """One walk over the schema: each key, closed value and pattern with where it was
    first seen, and the vocabulary (values, patterns) each key draws on."""

    def __init__(self, schema):
        self.definitions = schema.get("$defs", {})
        self.keys = collections.OrderedDict()       # property name -> where first seen
        self.values = collections.OrderedDict()     # closed string value -> where
        self.patterns = collections.OrderedDict()   # regex -> where
        self.key_vocabulary = collections.defaultdict(lambda: (set(), []))

    def properties(self, node, path):
        for key, sub in node.get("properties", {}).items():
            self.keys.setdefault(key, path)
            _add_vocabulary(self.definitions, sub, self.key_vocabulary[key])
        names = node.get("propertyNames")
        if isinstance(names, dict) and "enum" in names:
            extra = node.get("additionalProperties")
            for value in names["enum"]:
                if isinstance(value, str):
                    self.keys.setdefault(value, path + "/propertyNames")
                    if isinstance(extra, dict): _add_vocabulary(self.definitions, extra, self.key_vocabulary[value])

    def closed_values(self, node, path):
        for value in node.get("enum", ()):
            if isinstance(value, str):
                self.values.setdefault(value, path)
        if "const" in node and isinstance(node["const"], str):
            self.values.setdefault(node["const"], path)
        if node.get("type") == "string" and "pattern" in node:
            self.patterns.setdefault(node["pattern"], path)

    def walk(self, node, path):
        if isinstance(node, dict):
            self.properties(node, path)
            self.closed_values(node, path)
            for key, child in node.items():
                self.walk(child, path + "/" + key)
        elif isinstance(node, list):
            for index, child in enumerate(node):
                self.walk(child, path + "/%d" % index)


def _vocabularies(keys, key_vocabulary):
    """Which vocabulary each key draws on and which pattern classes it admits, so a value word
    does not resolve under a key that does not admit it (`{"width": "accent"}` is free text).
    Returns (vocabularies, key_vocabulary_ids, key_classes, integer_keys)."""
    vocabularies = collections.OrderedDict()   # (values, patterns) -> index
    key_vocabulary_ids = {}                    # key name -> vocab index
    key_classes = {}                           # key name -> set of FC_* names
    integer_keys = set()
    for key in keys:
        values, patterns = key_vocabulary.get(key, (set(), []))
        if "\0int" in values:
            values = values - {"\0int"}
            integer_keys.add(key)
        key_classes[key] = {PATTERN_CLASS[pattern] for pattern in patterns}
        if not values and not patterns:
            key_vocabulary_ids[key] = 0
            continue
        signature = (tuple(sorted(values)), tuple(patterns))
        if signature not in vocabularies:
            vocabularies[signature] = len(vocabularies) + 1
        key_vocabulary_ids[key] = vocabularies[signature]
    return vocabularies, key_vocabulary_ids, key_classes, integer_keys


def collect(schema):
    scan = _SchemaScan(schema)
    scan.walk(schema, "#")
    keys, values, patterns = scan.keys, scan.values, scan.patterns

    # One scanner per DISTINCT vocabulary, not one merged DFA over all of
    # them. The merged form is a 218 KB C file for this schema; the split form
    # is a few hundred bytes each, because a `size` scanner never has to
    # distinguish "fill" from "#aabbcc".
    for pattern in patterns:
        if pattern not in PATTERN_CLASS:
            sys.exit("lumilanggen: the schema has a `pattern` this generator does "
                     "not recognise:\n    %s\n  at %s\n"
                     "Add it to PATTERN_CLASS and give luminode.c a recogniser, or "
                     "the parser will read that syntax as free text without "
                     "saying so." % (pattern, patterns[pattern]))

    vocabularies, key_vocabulary_ids, key_classes, integer_keys = _vocabularies(keys, scan.key_vocabulary)
    # Which vocabularies each value word belongs to, as a bitmask.
    word_masks = collections.defaultdict(int)
    for signature, index in vocabularies.items():
        for word in signature[0]:
            word_masks[word] |= 1 << index
    # Does any key that admits a dimension pattern also admit a bare integer?
    # That is what puts the empty-suffix row in the table.
    bare_int = any(key in integer_keys and {"LUMIC_PCT", "LUMIC_MM"} & key_classes[key] for key in keys)
    return keys, values, patterns, vocabularies, key_vocabulary_ids, key_classes, word_masks, bare_int


_cid_seen = {}
def cid(s, prefix):
    """A C identifier for a schema string. Two different schema strings that
    would collapse to the same identifier get a suffix rather than a
    redeclaration error at compile time."""
    t = re.sub(r"[^A-Za-z0-9]", "_", s).upper()
    if not t or not re.match(r"^[A-Z_]", t):
        t = "X" + t
    name = prefix + t
    prev = _cid_seen.get(name)
    if prev is None:
        _cid_seen[name] = s
        return name
    if prev == s:
        return name
    n = 2
    while _cid_seen.get(name + "_%d" % n) not in (None, s):
        n += 1
    _cid_seen[name + "_%d" % n] = s
    return name + "_%d" % n

# ------------------------------------------------------------------ emitters
BANNER = ("/* GENERATED by tools/lumilanggen.py from lumilang-tools/packages/lumilangcheck/names.json and\n"
          " * lumilang.schema.json.\n"
          " * DO NOT EDIT. Run `python3 tools/lumilanggen.py` after a schema\n"
          " * change; `--check` fails if the committed output is stale. */\n")

def emit_ids(keys, vals, pats, vocabs):
    L = [BANNER, "#ifndef LUMILANG_IDS_H", "#define LUMILANG_IDS_H", "",
         "/* A key id. LUMIK_NONE is \"this value is not an object member\";",
         " * LUMIK_UNKNOWN is \"a member whose name the schema does not know\" -",
         " * which is not an error: SPEC.md section 10 requires it to be",
         " * ignored and NAMED, and luminode keeps the span so it can be. */",
         "enum lumilang_key {", "    LUMIK_NONE = 0,", "    LUMIK_UNKNOWN = 1,"]
    for i, k in enumerate(keys):
        L.append("    %-28s = %d,   /* \"%s\" */" % (cid(k, "LUMIK_"), i + 2, k))
    L += ["    LUMIK__COUNT = %d," % (len(keys) + 2), "};", "",
          "/* A value drawn from a closed vocabulary the schema states, or",
          " * matching one of its `pattern` regexes. LUMIVV_FREE means the value",
          " * is free text and its span is the value. */",
          "enum lumilang_value {",
         "    LUMIVV_FREE = 0,   /* free text: the span IS the value */"]
    n = 1
    for v in vals:
        L.append("    %-28s = %d,   /* \"%s\" */" % (cid(v, "LUMIVV_"), n, v)); n += 1
    L += ["", "    /* The value syntaxes that are not words. `luminode.c` decodes",
          "     * these by hand; there is no generated automaton. */"]
    for nm, note in (("LUMIVV_PX",  "a bare integer: device pixels"),
                     ("LUMIVV_MM",  "millimetres, \"14mm\" or \"1.5mm\""),
                     ("LUMIVV_PCT", "per cent of the parent, 1..100"),
                     ("LUMIVV_HEX", "#rrggbb")):
        L.append("    %-28s = %d,   /* %s */" % (nm, n, note)); n += 1
    L += ["    LUMIVV__COUNT = %d," % n, "};", "",
          "/* What a key's value syntax may be, beyond its vocabulary of words.",
          " * One bit per pattern class the schema states for that key. */",
          "#define LUMIC_PCT   0x01u",
          "#define LUMIC_MM    0x02u",
          "#define LUMIC_HEX   0x04u",
          "#define LUMIC_NAME  0x08u   /* free text; deliberately no recogniser */",
          "#define LUMIC_DIM   (LUMIC_PCT | LUMIC_MM)", "",
          "/* What the generator found in the schema. A test asserts these, so",
          " * a schema that grows a key without a regeneration is caught. */",
          "#define LUMILANG_N_KEYS      %d" % len(keys),
          "#define LUMILANG_N_VALUES    %d" % len(vals),
          "#define LUMILANG_N_PATTERNS  %d" % len(pats),
          "#define LUMILANG_N_VOCABS    %d" % len(vocabs),
          "/* The value syntaxes that are not words: LUMIVV_PX/MM/PCT/HEX. */",
          "#define LUMILANG_N_SYNTAXES  4", "",
          "/* A key span the schema does not name is not an error. */",
          "int lumilang_key_id(const char *s, unsigned len);",
          "",
          "/* The schema's own spelling of a key id, for a report a person",
          " * reads and for the identity test. NULL for LUMIK_NONE/LUMIK_UNKNOWN,",
          " * whose spelling is the document's, not the schema's. */",
          "const char *lumilang_key_name(int id);",
          "",
          "/* The schema's own spelling of a value id, for the two closed",
          " * vocabularies the renderer hands on to another subsystem as a C",
          " * string - a colour token and a font role. NULL for LUMIVV_FREE and",
          " * for the non-word syntaxes. */",
          "const char *lumilang_value_name(int id);",
          "",
          "/* The word `p` as a VALUE of `key`, or LUMIVV_FREE. A word that the",
          " * schema does not admit under this key is free text, so",
          " * {\"width\": \"accent\"} does not resolve to a colour. */",
          "int lumilang_value_id(int key, const char *p, unsigned len);",
          "",
          "/* Which value syntaxes `key` admits: a mask of FC_*. */",
          "unsigned lumilang_key_classes(int key);",
          "",
          "/* The one call luminode.c makes: a string value, classified. Word",
          " * first, then the non-word syntaxes this key admits. */",
          "int lumilang_classify(int key, const char *p, unsigned len);",
          "",
          "#endif /* LUMILANG_IDS_H */"]
    return "\n".join(L) + "\n"

# The node kinds that read the same keys share a bit. A `repeat` is expanded,
# never built, so its bit is never tested and a key every other kind reads is K_ANY.
KIND_GROUP = {"col": "row"}
PATCH_ONLY = ("type", "class", "hidden", "padding")


def table_uses(table, kind, place, key):
    """Whether kind-keys.json has a `kind` use `key` set in `place`: read there, inert there or structural."""
    return (key in table["structural"] or key in table["reads"].get(kind, {}).get(place, [])
            or any(fnmatch.fnmatchcase(f"{kind}.{place}.{key}", cell) for entry in table["inert"] for cell in entry["cells"]))


def used_on_node(table, kind, keys):
    """Those of `keys` a `kind` uses on its node by kind-keys.json."""
    return {key for key in keys if table_uses(table, kind, "node", key)}


def node_kinds(definitions, table):
    """[(bit name, [t values], set of property names)] in dispatch order: what a kind's schema branch declares and
    kind-keys.json finds it using (a `repeat`, never built, keeps its branch)."""
    groups = collections.OrderedDict()
    for arm in definitions["node"]["allOf"]:
        t = arm["if"]["properties"]["type"]["const"]
        props = set(definitions[arm["then"]["$ref"].rsplit("/", 1)[-1]]["properties"])
        g = groups.setdefault(KIND_GROUP.get(t, t), ([], set()))
        g[0].append(t)
        g[1].update(props if t == "repeat" else used_on_node(table, t, props))
    if len(groups) > 16:   # KNOWN_KINDS is uint16_t: a 17th bit would truncate to no kind at all
        sys.exit(f"lumilanggen: {len(groups)} node kinds, more than KNOWN_KINDS' 16 bits; widen it in emit_tables")
    return [("K_" + g.upper(), ts, props) for g, (ts, props) in groups.items()]


def emit_tables(schema, table):
    """KNOWN_KINDS and CLASS_IDX1, which lumilang.c alone includes."""
    defs = schema["$defs"]
    kinds = node_kinds(defs, table)
    nodes = {n for n, _, _ in kinds if n != "K_REPEAT"}
    L = [BANNER, "#ifndef LUMILANG_TABLES_H", "#define LUMILANG_TABLES_H", "",
         "/* One bit per node kind; row and col read the same keys. */",
         "enum {"]
    L += ["    %s = 0x%03x," % (n, 1 << i) for i, (n, _, _) in enumerate(kinds)]
    L += ["};", "#define K_ANY 0xFFFFu", "",
          "/* Which kinds read a key: those whose schema branch declares it and kind-keys.json finds read. */",
          "static const uint16_t KNOWN_KINDS[LUMIK__COUNT] = {"]
    for k in sorted({p for _, _, props in kinds for p in props}):
        readers = [n for n, _, props in kinds if k in props]
        mask = "K_ANY" if nodes <= set(readers) else " | ".join(readers)
        L.append("    [%s] = %s," % (cid(k, "LUMIK_"), mask))
    L += ["};", "",
          "/* A class's layout keys, one-based: $defs/patch minus %s. */" % ", ".join(PATCH_ONLY),
          "static const unsigned char CLASS_IDX1[LUMIK__COUNT] = {"]
    layout = [k for k in defs["patch"]["properties"] if k not in PATCH_ONLY]
    L += ["    [%s] = %d," % (cid(k, "LUMIK_"), i + 1) for i, k in enumerate(layout)]
    L += ["};", "", "#endif /* LUMILANG_TABLES_H */"]
    return "\n".join(L) + "\n"


def c_pool_lines(words):
    """The NUL-separated pool as C string literals, one closed per word so a
    `\\0` never runs into the next word's first character."""
    out, line = [], ""
    for w in words:
        piece = '"' + w.replace("\\", "\\\\").replace('"', '\\"') + '\\0"'
        if len(line) + len(piece) > 72:
            out.append("    " + line)
            line = ""
        line += piece
    return out + ["    " + line + ";"]


WORDS_LOOKUP_C = r"""
/* The word `s`..`s + len` names, or -1: a binary search among the words of
 * that length. A span into the document is NOT NUL-terminated, and nothing
 * here reads past `len`. */
static int word_of(const char *s, unsigned len)
{
    if (len == 0 || len > LONGEST_WORD) return -1;
    int lo = lumilang_word_by_len[len], hi = lumilang_word_by_len[len + 1] - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;   /* never negative, so a shift halves it */
        const char *w = lumilang_word_pool + lumilang_word_off[mid];
        /* The first byte settles most probes without a call. */
        int cmp = (unsigned char) s[0] - (unsigned char) w[0];
        if (cmp == 0) cmp = memcmp(s + 1, w + 1, len - 1);
        if (cmp == 0) return mid;
        if (cmp < 0) hi = mid - 1;
        else lo = mid + 1;
    }
    return -1;
}

/* A miss is LUMIK_UNKNOWN and the caller keeps the span - SPEC.md section 10. */
int lumilang_key_id(const char *s, unsigned len)
{
    int w = len ? word_of(s, len) : -1;
    return w < 0 ? LUMIK_UNKNOWN : lumilang_word_key[w];
}

const char *lumilang_key_name(int id)
{
    return (id > LUMIK_UNKNOWN && id < LUMIK__COUNT)
        ? lumilang_word_pool + lumilang_word_off[lumilang_key_word[id]] : 0;
}

const char *lumilang_value_name(int id)
{
    return (id > LUMIVV_FREE && id < LUMIVV_PX)
        ? lumilang_word_pool + lumilang_word_off[lumilang_value_word[id]] : 0;
}

unsigned lumilang_key_classes(int key)
{
    return (key > LUMIK_UNKNOWN && key < LUMIK__COUNT) ? lumilang_cls_of_key[key] : 0u;
}

/* The word must be one this KEY admits, or {"width": "accent"} is a colour. */
int lumilang_value_id(int key, const char *p, unsigned len)
{
    if (key <= LUMIK_UNKNOWN || key >= LUMIK__COUNT || !len) return LUMIVV_FREE;
    unsigned voc = lumilang_voc_of_key[key];
    int w = voc ? word_of(p, len) : -1;
    if (w < 0 || !(lumilang_voc_masks[lumilang_word_voc[w]] & (1ull << voc))) return LUMIVV_FREE;
    return lumilang_word_val[w];
}
"""


def key_tables(keys, vals, keyvoc, keycls, at, key_of, val_of):
    """Per-key and per-value C tables: a word index, a vocabulary, the syntaxes."""
    index = "uint8_t" if len(at) <= 256 else "uint16_t"   # holds every word index, 0..len - 1
    L = ["/* Each key's and each value's word, for its schema spelling. */",
         "static const %s lumilang_key_word[LUMIK__COUNT] = {" % index]
    L += ["    [%s] = %d," % (key_of[k], at[k]) for k in keys]
    L += ["};", "", "static const %s lumilang_value_word[LUMIVV__COUNT] = {" % index]
    L += ["    [%s] = %d," % (val_of[v], at[v]) for v in vals]
    L += ["};", "", "/* Which vocabulary each key draws its words from. */",
          "static const unsigned char lumilang_voc_of_key[LUMIK__COUNT] = {"]
    L += ["    [%s] = %d," % (key_of[k], keyvoc.get(k, 0)) for k in keys if keyvoc.get(k, 0)]
    L += ["};", "", "/* Which non-word value syntaxes each key admits. */",
          "static const unsigned char lumilang_cls_of_key[LUMIK__COUNT] = {"]
    for k in keys:
        cls = sorted(keycls.get(k, ()))
        if cls:
            L.append("    [%s] = %s," % (key_of[k], " | ".join(cls)))
    L.append("};")
    return L


def vocabulary_tables(words, word_masks):
    """The distinct sets of vocabularies a word belongs to, and each word's set as a one-byte index."""
    masks = sorted({word_masks.get(word, 0) for word in words})
    mask_room(masks)
    index_of = {mask: index for index, mask in enumerate(masks)}
    lines = ["/* The distinct sets of vocabularies that admit a word as a value, one bit each. */",
             "static const uint64_t lumilang_voc_masks[%d] = {" % len(masks)]
    lines += ["    0x%016xull," % mask for mask in masks]
    lines += ["};", "", "/* Each word's set: an index into lumilang_voc_masks. */",
              "static const uint8_t lumilang_word_voc[N_WORDS] = {"]
    lines += ["    %2d,   /* %s */" % (index_of[word_masks.get(word, 0)], word) for word in words]
    return lines + ["};", ""]


def emit_words(keys, vals, keyvoc, keycls, wordvoc):
    """Every word the schema names, sorted by length then bytes, found by a
    binary search among the words of the span's own length.

    One table, not one per role: a word that is both a key and a value carries
    both meanings in one row. The words share one NUL-separated pool, so a
    name is a C string and every table indexes the pool instead of pointing."""
    words = sorted(set(keys) | set(vals), key=lambda w: (len(w.encode()), w.encode()))
    longest = len(words[-1].encode())
    word_room(words, keys, vals)
    at, off = {}, []
    pool = ""
    for n, w in enumerate(words):
        at[w] = n
        off.append(len(pool))
        pool += w + "\0"
    assert len(pool) < 65536
    key_of = {w: cid(w, "LUMIK_") for w in keys}
    val_of = {w: cid(w, "LUMIVV_") for w in vals}

    lines = [BANNER, "#include <stdint.h>", "#include <string.h>",
             '#include "lumilang_ids.h"', "",
             "/* Every word, NUL-separated: a name is a C string into it. */",
             "static const char lumilang_word_pool[] ="] + c_pool_lines(words)
    starts = [next((n for n, w in enumerate(words) if len(w.encode()) >= k), len(words))
              for k in range(longest + 2)]
    lines += ["", "#define N_WORDS %d" % len(words), "#define LONGEST_WORD %d" % longest, "",
              "/* Words are sorted by length, then bytes: those of length k are",
              " * [by_len[k], by_len[k + 1]). */",
              "static const %s lumilang_word_by_len[LONGEST_WORD + 2] = {" % word_int(words),
              "    " + ", ".join(str(x) for x in starts) + ",", "};", "",
              "/* Word n spans lumilang_word_pool[off[n]] .. off[n + 1] - 1, its NUL excluded. */",
              "static const uint16_t lumilang_word_off[N_WORDS + 1] = {"]
    lines += ["    " + ", ".join(str(offset) for offset in off[first:first + 12]) + "," for first in range(0, len(off), 12)]
    lines += ["    %d," % len(pool), "};", "",
              "/* A word as a key (LUMIK_UNKNOWN when it is not one) and as a value (LUMIVV_FREE). */",
              "static const uint8_t lumilang_word_key[N_WORDS] = {"]
    lines += ["    %s," % key_of.get(word, "LUMIK_UNKNOWN") for word in words]
    lines += ["};", "", "static const uint8_t lumilang_word_val[N_WORDS] = {"]
    lines += ["    %s," % val_of.get(word, "LUMIVV_FREE") for word in words]
    lines += ["};", ""] + vocabulary_tables(words, wordvoc)
    lines += key_tables(keys, vals, keyvoc, keycls, at, key_of, val_of)
    lines.append(WORDS_LOOKUP_C)
    return "\n".join(lines)

VALUE_HEAD_LINES = (
    '#include <string.h>', '#include "lumilang_ids.h"', "",
    "/* ------------------------------------------------------- generated DATA",
    " *",
    " * One row per value syntax the schema states that is NOT a word. Each",
    " * row is read off that pattern's own regex: the trailing literal run is",
    " * the suffix, an optional `(\\.[0-9]+)?` group is the fraction, and the",
    " * leading alternation gives the range where it is a finite one.",
    " *",
    " * ADD A UNIT TO THE SCHEMA AND IT APPEARS HERE, with no code written.",
    " */",
    "static const struct {",
    "    const char    *suf;",
    "    unsigned char  len;",
    "    unsigned char  vid;    /* the LUMIVV_* this syntax produces */",
    "    unsigned char  frac;   /* a fractional part is allowed */",
    "    unsigned short lo, hi; /* range on the integer part; hi==0: none */",
    "    unsigned char  cls;    /* the FC_* the KEY must admit; 0: any */",
    "} LUMIDIM_SUFFIX[] = {",
)

SCAN_DIMENSION_SOURCE = """/* ---------------------------------------------------- the fixed TEMPLATE
 *
 * Nothing below this line depends on lumilang. It is the same walker for any
 * schema this generator is pointed at: read the integer, take an optional
 * fraction, match the longest suffix, reject anything left over.
 *
 * Every argument is a span into the document text - not NUL-terminated - and
 * nothing here reads past `len`.
 */
static int scan_dim(const char *p, unsigned len, unsigned cls)
{
    unsigned i = 0, digits = 0, v = 0, frac = 0, k;

    while (i < len && p[i] >= '0' && p[i] <= '9') {
        if (v <= 65535u) v = v * 10u + (unsigned) (p[i] - '0');
        i++; digits++;
    }
    if (digits == 0) return LUMIVV_FREE;

    if (i < len && p[i] == '.') {
        unsigned f = 0;
        i++;
        while (i < len && p[i] >= '0' && p[i] <= '9') { i++; f++; }
        if (f == 0) return LUMIVV_FREE;
        frac = 1;
    }

    for (k = 0; k < sizeof LUMIDIM_SUFFIX / sizeof *LUMIDIM_SUFFIX; k++) {
        /* The KEY has to admit this syntax, not merely admit some dimension.
         * Without this line every key that takes millimetres also took a
         * percentage, because the caller's gate is the union of the two -
         * which is issue #65's mechanism, one line before it was needed:
         * `padding` is $defs/length (integer or "Nmm", no `%`) and
         * lumilang_classify(LUMIK_PADDING, "50%") returned LUMIVV_PCT anyway. The renderer
         * then read it as an LVGL coordinate and inset by 536,870,962 px. */
        if (LUMIDIM_SUFFIX[k].cls && !(cls & LUMIDIM_SUFFIX[k].cls)) continue;
        if (len - i != LUMIDIM_SUFFIX[k].len) continue;
        if (LUMIDIM_SUFFIX[k].len
            && memcmp(p + i, LUMIDIM_SUFFIX[k].suf, LUMIDIM_SUFFIX[k].len) != 0) continue;
        if (frac && !LUMIDIM_SUFFIX[k].frac) return LUMIVV_FREE;
        if (LUMIDIM_SUFFIX[k].hi
            && (v < LUMIDIM_SUFFIX[k].lo || v > LUMIDIM_SUFFIX[k].hi)) return LUMIVV_FREE;
        return (int) LUMIDIM_SUFFIX[k].vid;
    }
    return LUMIVV_FREE;
}"""

SCAN_HEX_SOURCE = """
/* `#` and exactly LUMIHEX_DIGITS hex digits. Also a fixed template; the digit
 * count is the datum, taken from the schema's own regex.
 *
 * It runs only after the word lookup has MISSED, so it is not on the path
 * every "fill" and "14mm" walks; the colours documents write come here. */
static int scan_hex(const char *p, unsigned len)
{
    unsigned i;
    if (len != LUMIHEX_DIGITS + 1u || p[0] != '#') return LUMIVV_FREE;
    for (i = 1; i <= LUMIHEX_DIGITS; i++) {
        char c = p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')
              || (c >= 'A' && c <= 'F'))) return LUMIVV_FREE;
    }
    return LUMIVV_HEX;
}"""

CLASSIFY_SOURCE = """
/* A string value, classified: a word first, then only the syntaxes the schema
 * says THIS key admits. Free text falls through with its span, which is the
 * common case and costs one word search. */
int lumilang_classify(int key, const char *p, unsigned len)
{
    unsigned cls;
    int v = lumilang_value_id(key, p, len);
    if (v != LUMIVV_FREE) return v;
    cls = lumilang_key_classes(key);
    if (cls & LUMIC_DIM) { v = scan_dim(p, len, cls); if (v != LUMIVV_FREE) return v; }"""


def _hex_digits(pattern, digits):
    """The `{N}` of a hex pattern's digit class; `digits` stays when it has none."""
    for kind, _text, quantifier in (atoms(pattern[1:-1] if pattern.startswith("^") else pattern) or []):
        if kind == "cls" and quantifier.startswith("{"):
            digits = int(quantifier.strip("{}").split(",")[0])
    return digits


def _suffix_rows(patterns, bare_int):
    """The suffix table's rows, longest suffix first, and the hex digit count (0: none)."""
    rows, hexdigits = [], 0
    for pattern in patterns:
        cls = PATTERN_CLASS[pattern]
        if cls == "LUMIC_HEX":
            hexdigits = _hex_digits(pattern, hexdigits)
        elif cls in ("LUMIC_PCT", "LUMIC_MM"):
            got = dim_facts(pattern)
            if got is None:
                sys.exit("lumilanggen: cannot read pattern as a dimension: %s" % pattern)
            suffix, fraction, low, high = got
            rows.append((suffix, {"LUMIC_PCT": "LUMIVV_PCT", "LUMIC_MM": "LUMIVV_MM"}[cls],
                         fraction, low, high, pattern, cls))
    if bare_int:
        # A bare integer is admitted wherever any dimension is, which is what
        # `0` means here: no class bit is required of the key.
        rows.append(("", "LUMIVV_PX", False, 0, 0, "a bare integer alternative", "0"))
    # longest suffix first, so "match the longest suffix" is a linear scan
    rows.sort(key=lambda row: -len(row[0]))
    return rows, hexdigits


def emit_value(pats, bare_int):
    """The suffix TABLE, read off the schema's regexes, and the fixed WALKER
    that uses it. The walker below is byte-identical for every schema; only
    the rows above it come from `lumilang.schema.json`."""
    rows, hexdigits = _suffix_rows(pats, bare_int)
    lines = [BANNER, *VALUE_HEAD_LINES]
    for suffix, value_id, fraction, low, high, why, cls in rows:
        lines.append('    { "%s", %d, %-7s %d, %4d, %4d, %-7s },   /* %s */'
                     % (suffix, len(suffix), value_id + ",", 1 if fraction else 0, low, high,
                        cls + ",", why))
    lines += ["};", ""]
    if hexdigits:
        lines += ["/* From /%s/. */" % next(x for x in pats if PATTERN_CLASS[x] == "LUMIC_HEX"),
                  "#define LUMIHEX_DIGITS %d" % hexdigits, ""]
    lines.append(SCAN_DIMENSION_SOURCE)
    if hexdigits:
        lines.append(SCAN_HEX_SOURCE)
    lines.append(CLASSIFY_SOURCE)
    if hexdigits:
        lines.append("    if (cls & LUMIC_HEX) { v = scan_hex(p, len); if (v != LUMIVV_FREE) return v; }")
    lines += ["    return LUMIVV_FREE;", "}"]
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------- main
# @req FMT-4
def ordered(names, found, what):
    """`found` in names.json's order, refusing any word the two disagree on."""
    listed = names[what]
    bad = [w for w in listed if not WORD.match(w)]
    missing, extra = set(found) - set(listed), set(listed) - set(found)
    if bad or missing or extra or len(set(listed)) != len(listed):
        sys.exit("lumilanggen: names.json and the schema disagree on %s:%s%s%s%s"
                 % (what,
                    "\n  not kebab-case: " + " ".join(bad) if bad else "",
                    "\n  in the schema only: " + " ".join(sorted(missing)) if missing else "",
                    "\n  in names.json only: " + " ".join(sorted(extra)) if extra else "",
                    "\n  listed twice" if len(set(listed)) != len(listed) else ""))
    return collections.OrderedDict((w, found[w]) for w in listed)


def build(schema, names):
    """Everything names.json and the schema decide, as {filename: text}.
    Writes nothing."""
    keys, vals, pats, vocabs, keyvoc, keycls, wordvoc, bare_int = collect(schema)
    vocab_room(vocabs)
    keys, vals = ordered(names, keys, "keys"), ordered(names, vals, "values")
    files = {"lumilang_ids.h": emit_ids(keys, vals, pats, vocabs),
             "lumilang_words.c": emit_words(keys, vals, keyvoc, keycls, wordvoc),
             "lumilang_value.c": emit_value(pats, bare_int),
             "lumilang_tables.h": emit_tables(schema, json.loads(KIND_KEYS.read_text()))}
    return files, (keys, vals, pats, vocabs)


def do_check(out, files):
    """Compare, touching nothing. Returns the stale names."""
    stale = []
    for name, text in files.items():
        p = out / name
        if not p.exists():
            stale.append(name + " (missing)")
        elif p.read_text() != text:
            stale.append(name)
    for p in sorted(out.glob("*")):
        if p.name not in files:
            stale.append(p.name + " (no longer generated)")
    return stale


def selftest_word_room(want):
    """65535 words fit the word index; 65536 are refused by a clean exit, not an assert -O strips."""
    for n in (255, 256, 65535, 65536):
        try:
            word_room([f"w{i}" for i in range(n)], [], [])
            refused = False
        except SystemExit:
            refused = True
        want(refused == (n > 65535), "%d words %s" % (n, "are refused, cleanly" if n > 65535 else "fit"))
    want(word_int(["w"] * 255) == "uint8_t" and word_int(["w"] * 256) == "uint16_t", "a 256th word widens by_len")


def selftest_mask_room(want):
    """256 distinct masks fit the one-byte index; 257 are refused by a clean exit."""
    for count in (256, 257):
        try:
            mask_room(range(count))
            refused = False
        except SystemExit:
            refused = True
        want(refused == (count > 256), "%d distinct masks %s" % (count, "are refused, cleanly" if count > 256 else "fit"))


def selftest():
    """Prove --check, by breaking things and watching it fail.

    A guard nobody has seen fail is a guard nobody should trust. This makes
    every way it can fail into a test, and - because the bug it is protecting
    against was `--check` writing before it compared - it also asserts that a
    check leaves every byte of the tree exactly as it found it."""
    import hashlib, tempfile
    me = [sys.executable, str(pathlib.Path(__file__).resolve())]

    def check(d):
        r = subprocess.run(me + ["--check", "--out", str(d)],
                           capture_output=True, text=True)
        return r.returncode, (r.stdout + r.stderr)

    def digest(d):
        return {p.name: hashlib.md5(p.read_bytes()).hexdigest()
                for p in sorted(pathlib.Path(d).glob("*"))}

    fails = []
    def want(cond, what):
        print("  %-4s %s" % ("ok" if cond else "FAIL", what))
        if not cond: fails.append(what)

    with tempfile.TemporaryDirectory(prefix="lumilanggen-selftest-") as tmp:
        d = pathlib.Path(tmp) / "generated"
        d.mkdir()
        r = subprocess.run(me + ["--out", str(d)], capture_output=True, text=True)
        if r.returncode:
            sys.exit("selftest: could not generate a tree to test against:\n"
                     + r.stdout + r.stderr)
        names = sorted(p.name for p in d.glob("*"))
        want(len(names) == 4, "a generated tree has %d files" % len(names))
        selftest_word_room(want)
        selftest_mask_room(want)

        before = digest(d)
        rc, out = check(d)
        want(rc == 0, "a fresh tree passes --check")
        want(digest(d) == before,
             "--check WROTE NOTHING (this is the bug it had: it regenerated "
             "before comparing, so it could never see drift)")

        for name in names:
            p = d / name
            keep = p.read_bytes()

            p.write_bytes(keep + b"\n/* drift */\n")
            rc, out = check(d)
            want(rc != 0 and name in out, "a modified %s is caught" % name)

            p.write_bytes(b"")
            rc, out = check(d)
            want(rc != 0 and name in out, "an emptied %s is caught" % name)

            p.unlink()
            rc, out = check(d)
            want(rc != 0 and name in out, "a missing %s is caught" % name)

            p.write_bytes(keep)

        (d / "lumilang_leftover.c").write_text("/* from a generator that is gone */\n")
        rc, out = check(d)
        want(rc != 0 and "lumilang_leftover.c" in out,
             "a file no longer generated is caught")
        (d / "lumilang_leftover.c").unlink()

        rc, out = check(d)
        want(rc == 0, "and the tree passes again once it is put back")

        # @req FMT-4 - the word list and the schema cannot drift apart.
        names = json.loads(NAMES.read_text())
        for bad, what in ((dict(names, keys=names["keys"] + ["unheard_of"]),
                           "a word in names.json the schema does not name"),
                          (dict(names, keys=names["keys"][1:]),
                           "a schema word names.json does not list"),
                          (dict(names, keys=["stroke_width" if k == "stroke-width" else k
                                             for k in names["keys"]]),
                           "a word that is not kebab-case")):
            p = pathlib.Path(tmp) / "names.json"
            p.write_text(json.dumps(bad))
            r = subprocess.run(me + ["--check", "--out", str(d), "--names", str(p)],
                               capture_output=True, text=True)
            want(r.returncode != 0 and "disagree" in r.stdout + r.stderr,
                 "%s is refused" % what)

    print("\nlumilanggen selftest: %d failure(s)" % len(fails))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(
        description="Generate lumilang's word table, value tables and node-kind "
                    "tables from lumilang-tools/packages/lumilangcheck/names.json and lumilang.schema.json.")
    ap.add_argument("--check", action="store_true",
                    help="regenerate into a SCRATCH directory and fail if the "
                         "committed output differs. Read-only: it never writes "
                         "into the output directory, which is what lets it "
                         "detect drift and what makes it safe to run in CI")
    ap.add_argument("--selftest", action="store_true",
                    help="prove --check by breaking the output and watching it "
                         "fail, including that a check writes nothing")
    ap.add_argument("--out", metavar="DIR", default=None,
                    help="where the generated files live "
                         "(default: lumilang/engine/generated). Used by --selftest")
    ap.add_argument("--names", metavar="FILE", default=None,
                    help="the word list (default: lumilang-tools/packages/lumilangcheck/names.json). Used by --selftest")
    A = ap.parse_args()

    global OUT, NAMES
    if A.out:
        OUT = pathlib.Path(A.out)
    if A.names:
        NAMES = pathlib.Path(A.names)
    if A.selftest:
        return selftest()

    schema = json.loads(SCHEMA.read_text())
    files, (keys, vals, pats, vocabs) = build(schema, json.loads(NAMES.read_text()))

    if A.check:
        # Read-only: `--check` must run on a read-only checkout and never repair
        # what it is inspecting.
        stale = do_check(OUT, files)
        if stale:
            sys.exit("lumilanggen: STALE, regenerate with `python3 tools/lumilanggen.py`:\n  "
                     + "\n  ".join(stale))
        print("lumilanggen: ok - committed output matches the schema")
        return 0

    OUT.mkdir(parents=True, exist_ok=True)
    for name in sorted(set(p.name for p in OUT.glob("*")) - set(files)):
        (OUT / name).unlink()
    for name, text in files.items():
        (OUT / name).write_text(text)

    print("lumilanggen: %d keys + %d values = %d distinct words (%d are both), "
          "%d patterns in %d classes, %d vocabularies"
          % (len(keys), len(vals), len(set(keys) | set(vals)),
             len(set(keys) & set(vals)), len(pats),
             len({PATTERN_CLASS[x] for x in pats}), len(vocabs)))
    for name in files:
        print("  wrote %s/%s" % (OUT.name, name))
    return 0

if __name__ == "__main__":
    sys.exit(main())
