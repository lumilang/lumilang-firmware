#!/usr/bin/env python3
"""Generate lumilang's key table and value scanners from `lumilang/lumilang.schema.json`.

The schema is the source of truth. This reads it and writes, into
`panel/main/generated/`:

    lumilang_ids.h         the key ids (LUMIK_*), value ids (LUMIVV_*), the pattern
                        classes, and the counts a test can assert against
    lumilang_words.gperf   gperf input: ONE table over every word the schema
                        names - the 73 property names and the 73 closed
                        string values, 134 distinct words because 12 are both
    lumilang_words.c       gperf output, committed
    lumilang_tables.h      which node kinds read a key (KNOWN_KINDS, kind_of())
                        and a class's layout keys (CLASS_IDX1); lumilang.c only

**Output is committed, not built.** A build that regenerated these would make
the schema a build dependency of the firmware and would need gperf on every
builder. Instead `--check` re-runs the generator and diffs, so CI can
fail a schema change that was not regenerated.

Why each tool:

  gperf  a word - a key OR a value - arrives as a span into the document
         text, with no NUL. gperf emits `memcmp(str + 1, s + 1, len - 1)`,
         which is span-safe as it stands, and it is the reason gperf is here
         rather than a hand-rolled trie.

ONE TABLE, TWO ID COLUMNS, AND WHY

Keys and values are one perfect hash over 134 words, not two hashes over 73
and 73. **Twelve words are both** - `bg`, `border`, `color`, `opa`, `scroll`,
`wrap`, and the six size-class names - so two tables would carry them twice,
and would carry two hash functions and two sets of length and index tables to
answer questions that never both arise about the same span. One entry says
what a word means as a key and what it means as a value; `lumilang_key_id()`
reads one column and `lumilang_value_id()` the other.

WHAT IS **NOT** GENERATED, AND WHY

The schema's six `pattern` regexes are NOT compiled into an automaton. A
generated DFA that kept `#aabbcc` separable from `fill` at every state came to
114,065 bytes of committed C - 597 states, 4,158 case arms - which is
code-driven and so lands in `.text`, for a stage that is 2.08% of a build. It
also spent that on a hex-colour syntax **no shipped document uses**: zero
across every `*.lumi.json`; the only hex in the tree is `lumilang/theme.json`,
which is not a lumilang document.

GENERATED DATA, FIXED TEMPLATE - THE DISTINCTION THAT DECIDES THE SHAPE

gperf generates a TABLE plus a small fixed lookup. re2c generates a PROGRAM.
That is the difference, and it is the whole reason one survived the cut and
the other did not. Everything this file emits follows the gperf model:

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
     `test_luminode.py` already guard the tables; this puts the decoder inside
     the same guard.

Three of the six patterns - `name`, `scoped_name`, `motion.kind` - carry no
data at all: the value is free text and the span IS the value. They get no
recogniser, because whether a name is well-formed is a validation question and
`lumilangcheck` owns it.

A pattern this generator does not recognise is a hard error rather than a
silent omission - see PATTERN_CLASS - so the schema cannot grow a value syntax
the parser quietly reads as free text.
"""
import json, sys, re, collections, subprocess, argparse, pathlib

# The schema's `pattern` regexes, and what each one MEANS to the parser. A
# pattern that is not in here stops the generator: the alternative is a schema
# that grows a value syntax `luminode.c` silently reads as free text.
#
#   LUMIC_PCT / LUMIC_MM  carry a number and a unit; luminode.c decodes them
#   LUMIC_HEX          carries a colour; luminode.c decodes it, on a miss only
#   LUMIC_NAME         carries nothing - the span IS the value, and whether it is
#                   a well-formed name is a validation question, not a parse
#                   one, so there is deliberately no recogniser for it
PATTERN_CLASS = {
    r"^(100|[1-9][0-9]?)%$":       "LUMIC_PCT",
    r"^[0-9]+(\.[0-9]+)?mm$":      "LUMIC_MM",
    r"^#[0-9a-fA-F]{6}$":          "LUMIC_HEX",
    r"^[a-z][a-z0-9_.]{0,31}$":    "LUMIC_NAME",
    r"^\.?[a-z][a-z0-9_.]{0,31}$": "LUMIC_NAME",
    r"^[a-z][a-z0-9_]{0,23}$":     "LUMIC_NAME",
}

# ------------------------------------------------- reading a pattern as data
#
# These are deliberately mechanical: they read facts OFF the regex rather than
# restating them. What a pattern MEANS (PATTERN_CLASS above) is a declaration;
# its suffix, whether it admits a fraction, and what range it accepts are
# derived here, so a schema that changes `14mm` to `14px` needs no edit.

def atoms(body):
    """Split a regex body into atoms: a literal, a [class] or a (group), each
    with whatever quantifier follows it. Returns None for anything this does
    not understand, which is how an unreadable pattern becomes a hard error
    rather than a wrong table."""
    out, i = [], 0
    while i < len(body):
        if body[i] == "\\":
            if i + 1 >= len(body): return None
            a, i = ("lit", body[i + 1]), i + 2
        elif body[i] == "[":
            j = body.find("]", i + 1)
            if j < 0: return None
            a, i = ("cls", body[i + 1:j]), j + 1
        elif body[i] == "(":
            d, j = 0, i
            while j < len(body):
                if body[j] == "(": d += 1
                elif body[j] == ")":
                    d -= 1
                    if d == 0: break
                j += 1
            if d: return None
            a, i = ("grp", body[i + 1:j]), j + 1
        elif body[i] in "|":
            a, i = ("alt", "|"), i + 1
        elif body[i] in ")?*+{}":
            return None
        else:
            a, i = ("lit", body[i]), i + 1
        q = ""
        while i < len(body) and body[i] in "?*+":
            q += body[i]; i += 1
        if i < len(body) and body[i] == "{":
            j = body.find("}", i)
            if j < 0: return None
            q += body[i:j + 1]; i = j + 1
        out.append((a[0], a[1], q))
    return out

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
SCHEMA = ROOT / "lumilang" / "lumilang.schema.json"
OUT = ROOT / "panel" / "main" / "generated"

# ---------------------------------------------------------------- collection
def collect(schema):
    keys = collections.OrderedDict()      # property name -> where first seen
    vals = collections.OrderedDict()      # closed string value -> where
    pats = collections.OrderedDict()      # regex -> where
    kvoc = collections.defaultdict(lambda: (set(), []))   # key -> (values, patterns)
    ints = set()                                          # keys admitting an integer
    defs = schema.get("$defs", {})

    def deref(n, depth=0):
        while isinstance(n, dict) and "$ref" in n and depth < 16:
            t = n["$ref"].split("/")[-1]
            if t not in defs: return n
            n = defs[t]; depth += 1
        return n

    def vocab_of(n, acc, depth=0):
        """Every string a slot may hold: the closed values, and the patterns.
        A slot that also admits a non-string (an integer, an object) simply
        contributes nothing for those - the scanner is only asked about
        strings, and the union across a key's contexts is what it dispatches
        on."""
        if depth > 8 or not isinstance(n, dict): return
        n = deref(n, depth)
        if not isinstance(n, dict): return
        for alt in n.get("oneOf", []) + n.get("anyOf", []):
            vocab_of(alt, acc, depth + 1)
        for v in n.get("enum", []):
            if isinstance(v, str): acc[0].add(v)
        if isinstance(n.get("const"), str): acc[0].add(n["const"])
        if n.get("type") == "string" and "pattern" in n:
            if n["pattern"] not in acc[1]: acc[1].append(n["pattern"])
        if n.get("type") == "integer": acc[0].add("\0int")

    def walk(n, path):
        if isinstance(n, dict):
            for k, sub in n.get("properties", {}).items():
                keys.setdefault(k, path)
                vocab_of(sub, kvoc[k])
            pn = n.get("propertyNames")
            if isinstance(pn, dict) and "enum" in pn:
                ap = n.get("additionalProperties")
                for v in pn["enum"]:
                    if isinstance(v, str):
                        keys.setdefault(v, path + "/propertyNames")
                        if isinstance(ap, dict): vocab_of(ap, kvoc[v])
            if "enum" in n:
                for v in n["enum"]:
                    if isinstance(v, str):
                        vals.setdefault(v, path)
            if "const" in n and isinstance(n["const"], str):
                vals.setdefault(n["const"], path)
            if n.get("type") == "string" and "pattern" in n:
                pats.setdefault(n["pattern"], path)
            for k, v in n.items():
                walk(v, path + "/" + k)
        elif isinstance(n, list):
            for i, v in enumerate(n):
                walk(v, path + "/%d" % i)

    walk(schema, "#")

    # One scanner per DISTINCT vocabulary, not one merged DFA over all of
    # them. The merged form is a 218 KB C file for this schema; the split form
    # is a few hundred bytes each, because a `size` scanner never has to
    # distinguish "fill" from "#aabbcc".
    for pat in pats:
        if pat not in PATTERN_CLASS:
            sys.exit("lumilanggen: the schema has a `pattern` this generator does "
                     "not recognise:\n    %s\n  at %s\n"
                     "Add it to PATTERN_CLASS and give luminode.c a recogniser, or "
                     "the parser will read that syntax as free text without "
                     "saying so." % (pat, pats[pat]))

    # Which of the 17 vocabularies a key draws on, and which pattern classes
    # it admits. The vocabulary index keeps a value word from resolving under
    # a key that does not admit it - `{"w": "accent"}` is free text, not a
    # colour - which is the discrimination the per-key scanners used to do.
    vocabs = collections.OrderedDict()     # (values, patterns) -> index
    keyvoc = {}                            # key name -> vocab index
    keycls = {}                            # key name -> set of FC_* names
    for k in keys:
        vs, ps = kvoc.get(k, (set(), []))
        if "\0int" in vs:
            vs = vs - {"\0int"}
            ints.add(k)
        kvoc[k] = (vs, ps)
        keycls[k] = {PATTERN_CLASS[x] for x in ps}
        if not vs and not ps:
            keyvoc[k] = 0
            continue
        sig = (tuple(sorted(vs)), tuple(ps))
        if sig not in vocabs:
            vocabs[sig] = len(vocabs) + 1
        keyvoc[k] = vocabs[sig]

    # Which vocabularies each value word belongs to, as a bitmask.
    wordvoc = collections.defaultdict(int)
    for sig, idx in vocabs.items():
        for w in sig[0]:
            wordvoc[w] |= 1 << idx
    # Does any key that admits a dimension pattern also admit a bare integer?
    # That is what puts the empty-suffix row in the table.
    bare_int = any(k in ints and {"LUMIC_PCT", "LUMIC_MM"} & keycls[k] for k in keys)
    return keys, vals, pats, vocabs, keyvoc, keycls, wordvoc, bare_int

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
BANNER = ("/* GENERATED by tools/lumilanggen.py from lumilang/lumilang.schema.json.\n"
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
          " * {\"w\": \"accent\"} does not resolve to a colour. */",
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
KIND_GROUP = {"row": "box", "col": "box"}
PATCH_ONLY = ("t", "s", "hidden", "pad")


def node_kinds(defs):
    """[(bit name, [t values], set of property names)] in dispatch order."""
    groups = collections.OrderedDict()
    for arm in defs["node"]["allOf"]:
        t = arm["if"]["properties"]["t"]["const"]
        props = set(defs[arm["then"]["$ref"].rsplit("/", 1)[-1]]["properties"])
        g = groups.setdefault(KIND_GROUP.get(t, t), ([], set()))
        g[0].append(t)
        g[1].update(props)
    return [("K_" + g.upper(), ts, props) for g, (ts, props) in groups.items()]


def emit_tables(schema):
    """KNOWN_KINDS, kind_of() and CLASS_IDX1, which lumilang.c alone includes."""
    defs = schema["$defs"]
    kinds = node_kinds(defs)
    nodes = {n for n, _, _ in kinds if n != "K_REPEAT"}
    L = [BANNER, "#ifndef LUMILANG_TABLES_H", "#define LUMILANG_TABLES_H", "",
         "/* One bit per node kind; box, row and col read the same keys. */",
         "enum {"]
    L += ["    %s = 0x%03x," % (n, 1 << i) for i, (n, _, _) in enumerate(kinds)]
    L += ["};", "#define K_ANY 0xFFFFu", "",
          "/* Which kinds read a key: those whose schema branch declares it. */",
          "static const uint16_t KNOWN_KINDS[LUMIK__COUNT] = {"]
    for k in sorted({p for _, _, props in kinds for p in props}):
        readers = [n for n, _, props in kinds if k in props]
        mask = "K_ANY" if nodes <= set(readers) else " | ".join(readers)
        L.append("    [%s] = %s," % (cid(k, "LUMIK_"), mask))
    L += ["};", "", "static unsigned kind_of(int voc)", "{", "    switch (voc) {"]
    for n, ts, _ in kinds:
        L.append("    %s return %s;" % (" ".join("case %s:" % cid(t, "LUMIVV_") for t in ts), n))
    L += ["    default: return 0;", "    }", "}", "",
          "/* A class's layout keys, one-based: $defs/patch minus %s. */" % ", ".join(PATCH_ONLY),
          "static const unsigned char CLASS_IDX1[LUMIK__COUNT] = {"]
    layout = [k for k in defs["patch"]["properties"] if k not in PATCH_ONLY]
    L += ["    [%s] = %d," % (cid(k, "LUMIK_"), i + 1) for i, k in enumerate(layout)]
    L += ["};", "", "#endif /* LUMILANG_TABLES_H */"]
    return "\n".join(L) + "\n"


def emit_gperf(keys, vals, keyvoc, keycls, wordvoc):
    """One perfect hash over every word the schema names.

    134 entries, not 73 + 73: twelve words are both a key and a value, and one
    entry carries both meanings rather than two tables carrying one each."""
    words = collections.OrderedDict()
    for k in keys: words.setdefault(k, [None, None])
    for v in vals: words.setdefault(v, [None, None])
    for k in keys: words[k][0] = cid(k, "LUMIK_")
    for v in vals: words[v][1] = cid(v, "LUMIVV_")

    L = ["%{", BANNER.rstrip(), "#include <string.h>",
         '#include "lumilang_ids.h"', "%}",
         "%language=ANSI-C",
         "%define hash-function-name lumilang_word_hash",
         "%define lookup-function-name lumilang_word_lookup",
         "%define slot-name name",
         "%struct-type", "%readonly-tables", "%compare-lengths", "%null-strings",
         "/* `key`  what this word means as an object member, or LUMIK_UNKNOWN",
         "   `val`  what it means as a value, or LUMIVV_FREE",
         "   `voc`  the vocabularies that admit it as a value, one bit each */",
         "struct lumilang_word { const char *name; short key; short val; unsigned voc; };",
         "%%"]
    for w, (kid, vid) in words.items():
        L.append("%s, %s, %s, 0x%08xu"
                 % (w, kid or "LUMIK_UNKNOWN", vid or "LUMIVV_FREE", wordvoc.get(w, 0)))
    L += ["%%", ""]

    L.append("static const char *const lumilang_key_names[LUMIK__COUNT] = {")
    L += ['    [%s] = "%s",' % (cid(k, "LUMIK_"), k) for k in keys]
    L.append("};")
    L.append("")
    L.append("/* The schema's own spelling of each value word. The renderer")
    L.append(" * reaches a colour token and a font role through this rather than")
    L.append(" * through the document's span: both are handed on to")
    L.append(" * lumilang_theme_rgb()/font_role() as C strings, and a span into the")
    L.append(" * document is not one - so without this table a value in a closed")
    L.append(" * vocabulary would have to be copied out on the hot path of every")
    L.append(" * style. It is flash, and it costs the renderer one index. */")
    L.append("static const char *const lumilang_value_names[LUMIVV__COUNT] = {")
    L += ['    [%s] = "%s",' % (cid(v, "LUMIVV_"), v) for v in vals]
    L.append("};")
    L.append("")
    L.append("/* Which vocabulary each key draws its words from. */")
    L.append("static const unsigned char lumilang_voc_of_key[LUMIK__COUNT] = {")
    for k in keys:
        L.append("    [%s] = %d," % (cid(k, "LUMIK_"), keyvoc.get(k, 0)))
    L.append("};")
    L.append("")
    L.append("/* Which non-word value syntaxes each key admits. */")
    L.append("static const unsigned char lumilang_cls_of_key[LUMIK__COUNT] = {")
    for k in keys:
        cls = sorted(keycls.get(k, ()))
        if cls:
            L.append("    [%s] = %s," % (cid(k, "LUMIK_"), " | ".join(cls)))
    L.append("};")
    L.append("""
/* Both entry points take a span into the document text: NOT NUL-terminated,
 * which is why gperf is here - its `%compare-lengths` output is a memcmp over
 * `len` and nothing reads past it. */
static const struct lumilang_word *lookup(const char *s, unsigned len)
{
    const struct lumilang_word *e;
    if (len == 0 || len > MAX_WORD_LENGTH) return 0;
    e = lumilang_word_lookup(s, (size_t) len);
    return (e && e->name) ? e : 0;
}

/* A miss is LUMIK_UNKNOWN and the caller keeps the span - SPEC.md section 10. */
int lumilang_key_id(const char *s, unsigned len)
{
    const struct lumilang_word *e = lookup(s, len);
    return e ? (int) e->key : LUMIK_UNKNOWN;
}

const char *lumilang_key_name(int id)
{
    return (id > LUMIK_UNKNOWN && id < LUMIK__COUNT) ? lumilang_key_names[id] : 0;
}

const char *lumilang_value_name(int id)
{
    return (id > LUMIVV_FREE && id < LUMIVV__COUNT) ? lumilang_value_names[id] : 0;
}

unsigned lumilang_key_classes(int key)
{
    return (key > LUMIK_UNKNOWN && key < LUMIK__COUNT) ? lumilang_cls_of_key[key] : 0u;
}

int lumilang_value_id(int key, const char *p, unsigned len)
{
    const struct lumilang_word *e;
    unsigned voc;
    if (key <= LUMIK_UNKNOWN || key >= LUMIK__COUNT) return LUMIVV_FREE;
    voc = lumilang_voc_of_key[key];
    if (voc == 0) return LUMIVV_FREE;
    e = lookup(p, len);
    /* The word has to be one this KEY admits. Without this check
     * {"w": "accent"} would resolve to a colour, which is the discrimination
     * the per-key scanners used to do and the only thing lost by merging
     * every vocabulary into one table. */
    if (!e || !(e->voc & (1u << voc))) return LUMIVV_FREE;
    return (int) e->val;
}
""")
    return "\n".join(L) + "\n"

def emit_value(pats, bare_int):
    """The suffix TABLE, read off the schema's regexes, and the fixed WALKER
    that uses it. The walker below is byte-identical for every schema; only
    the rows above it come from `lumilang.schema.json`."""
    rows, hexdigits = [], 0
    for pat in pats:
        cls = PATTERN_CLASS[pat]
        if cls == "LUMIC_HEX":
            f = atoms(pat[1:-1] if pat.startswith("^") else pat)
            for kind, _text, q in (f or []):
                if kind == "cls" and q.startswith("{"):
                    hexdigits = int(q.strip("{}").split(",")[0])
            continue
        if cls not in ("LUMIC_PCT", "LUMIC_MM"):
            continue
        got = dim_facts(pat)
        if got is None:
            sys.exit("lumilanggen: cannot read pattern as a dimension: %s" % pat)
        suf, frac, lo, hi = got
        rows.append((suf, {"LUMIC_PCT": "LUMIVV_PCT", "LUMIC_MM": "LUMIVV_MM"}[cls],
                     frac, lo, hi, pat, cls))
    if bare_int:
        # A bare integer is admitted wherever any dimension is, which is what
        # `0` means here: no class bit is required of the key.
        rows.append(("", "LUMIVV_PX", False, 0, 0, "a bare integer alternative", "0"))
    # longest suffix first, so "match the longest suffix" is a linear scan
    rows.sort(key=lambda r: -len(r[0]))

    L = [BANNER, '#include <string.h>', '#include "lumilang_ids.h"', "",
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
         "} LUMIDIM_SUFFIX[] = {"]
    for suf, vid, frac, lo, hi, why, cls in rows:
        L.append('    { "%s", %d, %-7s %d, %4d, %4d, %-7s },   /* %s */'
                 % (suf, len(suf), vid + ",", 1 if frac else 0, lo, hi,
                    cls + ",", why))
    L += ["};", ""]
    if hexdigits:
        L += ["/* From /%s/. */" % next(x for x in pats if PATTERN_CLASS[x] == "LUMIC_HEX"),
              "#define LUMIHEX_DIGITS %d" % hexdigits, ""]

    L += ["""/* ---------------------------------------------------- the fixed TEMPLATE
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
         * `pad` is $defs/length (integer or "Nmm", no `%`) and
         * lumilang_classify(LUMIK_PAD, "50%") returned LUMIVV_PCT anyway. The renderer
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
}"""]
    if hexdigits:
        L += ["""
/* `#` and exactly LUMIHEX_DIGITS hex digits. Also a fixed template; the digit
 * count is the datum, taken from the schema's own regex.
 *
 * It runs only after the word lookup has MISSED, so it is not on the path
 * every "fill" and "14mm" walks. No document in this tree uses one - zero
 * across every *.lumi.json - and it stays accepted because FMT-2 says the
 * format is what a person can write, and narrowing the public schema is a
 * separate decision from how it is parsed. */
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
}"""]

    L += ["""
/* A string value, classified: a word first, then only the syntaxes the schema
 * says THIS key admits. Free text falls through with its span, which is the
 * common case and costs one gperf probe. */
int lumilang_classify(int key, const char *p, unsigned len)
{
    unsigned cls;
    int v = lumilang_value_id(key, p, len);
    if (v != LUMIVV_FREE) return v;
    cls = lumilang_key_classes(key);
    if (cls & LUMIC_DIM) { v = scan_dim(p, len, cls); if (v != LUMIVV_FREE) return v; }"""]
    if hexdigits:
        L.append("    if (cls & LUMIC_HEX) { v = scan_hex(p, len); if (v != LUMIVV_FREE) return v; }")
    L += ["    return LUMIVV_FREE;", "}"]
    return "\n".join(L) + "\n"


# ---------------------------------------------------------------------- main
def run(tool, args, srcname):
    """Run a generator and return its output, or None if the tool is absent.

    The output must not depend on WHERE it was generated, or `--check` fails
    on every machine but the one that last ran it - so the tool writes to a
    temp file, and any absolute path it stamped into a comment is rewritten to
    the repository-relative name."""
    import tempfile, os
    try:
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "out.c")
            r = subprocess.run([tool] + args + ["--output-file", out],
                               capture_output=True, text=True)
            if r.returncode != 0:
                sys.exit("%s failed:\n%s" % (tool, r.stderr))
            if r.stderr.strip():
                for line in r.stderr.strip().splitlines():
                    print("  %s: %s" % (tool, line))
            text = pathlib.Path(out).read_text()
    except FileNotFoundError:
        print("  %-16s NOT INSTALLED - its output is left as committed" % tool)
        return None
    # Scrub build-host paths out of the generated banners. gperf stamps both
    # its input and its --output-file into a comment, and the output file is a
    # temporary directory that differs on every run - so without this `--check`
    # reports stale output immediately after generating it.
    text = text.replace(out, "panel/main/generated/" + srcname.rsplit(".", 1)[0] + ".c")
    for a in args:
        if a.startswith("/") or a.startswith("."):
            text = text.replace(a, "panel/main/generated/" + srcname)
    text = text.replace(str(OUT) + "/", "panel/main/generated/")
    return text

def build(schema):
    """Everything the schema decides, as {filename: text}. Writes nothing."""
    keys, vals, pats, vocabs, keyvoc, keycls, wordvoc, bare_int = collect(schema)
    files = {"lumilang_ids.h": emit_ids(keys, vals, pats, vocabs),
             "lumilang_words.gperf": emit_gperf(keys, vals, keyvoc, keycls, wordvoc),
             "lumilang_value.c": emit_value(pats, bare_int),
             "lumilang_tables.h": emit_tables(schema)}
    return files, (keys, vals, pats, vocabs)


def with_tools(files, workdir):
    """Run gperf over the input this generator just produced.

    `workdir` is where the .gperf is placed for gperf to read. In --check mode
    that is a SCRATCH directory, never the output directory - the whole point
    of --check is to compare against what is committed, and a check that
    rewrites its own inputs first cannot detect drift in them."""
    gp_path = pathlib.Path(workdir) / "lumilang_words.gperf"
    gp_path.write_text(files["lumilang_words.gperf"])
    gp = run("gperf", [str(gp_path)], "lumilang_words.gperf")
    if gp is not None:
        files["lumilang_words.c"] = gp
        return files, set()
    # gperf is not on this machine. That is not the same thing as the file
    # being stale, and until FMT-2 nothing noticed the difference because
    # nothing ran --check where gperf is absent: `do_check` saw a committed
    # lumilang_words.c that `files` had no entry for and reported it as "no
    # longer generated", so --check FAILED on every gperf-less machine. It
    # went unseen because no CI job ran it; test_luminode.py runs it now, and it
    # runs on a hosted runner.
    #
    # Name what could not be checked and carry on. Neither of the two wrong
    # answers is taken: it does not pass silently (the name is printed, and
    # do_check's caller repeats it), and it does not fail a machine for a
    # missing build tool it was never asked to have.
    return files, {"lumilang_words.c"}


def do_check(out, files, unchecked=()):
    """Compare, touching nothing. Returns (stale names, unchecked names).

    `unchecked` are outputs whose generator is not installed here. They are
    neither compared nor reported as stale - see with_tools()."""
    stale, skipped = [], []
    for name, text in files.items():
        p = out / name
        if not p.exists():
            stale.append(name + " (missing)")
        elif p.read_text() != text:
            stale.append(name)
    for p in sorted(out.glob("*")):
        if p.name in files:
            continue
        if p.name in unchecked:
            skipped.append(p.name)
        else:
            stale.append(p.name + " (no longer generated)")
    return stale, skipped


def selftest():
    """Prove --check, by breaking things and watching it fail.

    A guard nobody has seen fail is a guard nobody should trust. This makes
    every way it can fail into a test, and - because the bug it is protecting
    against was `--check` writing before it compared - it also asserts that a
    check leaves every byte of the tree exactly as it found it."""
    import hashlib, tempfile, os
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
        # Four with gperf, three without - lumilang_words.c is its output and the
        # generator says so rather than failing. This asserted `>= 4` and so
        # failed on every machine that does not have gperf, which is the same
        # conflation of "the tool is absent" with "the tree is wrong" that the
        # last two cases below are about. It was not seen because nothing in CI
        # runs --selftest and a lab has gperf.
        have_gperf = "lumilang_words.c" in names
        want(len(names) >= (4 if have_gperf else 3),
             "a generated tree has %d files (gperf %s)"
             % (len(names), "here" if have_gperf else "not installed"))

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

        # A generator that is not installed is NOT a stale file, and the two
        # were the same answer until FMT-2. `--check` reported gperf's output
        # as "no longer generated" on every machine without gperf, and nothing
        # noticed because no CI job ran --check where gperf is absent.
        # test_luminode.py runs it now, on a hosted runner. Faked by putting an
        # empty directory in front of gperf on PATH, which is what a machine
        # without it looks like from here.
        import os
        fake = pathlib.Path(tmp) / "nogperf"
        fake.mkdir(exist_ok=True)
        env = dict(os.environ, PATH=str(fake))
        # The file has to be THERE for the case to mean anything: what used to
        # happen is that --check found a committed lumilang_words.c that its own
        # `files` had no entry for and called it "no longer generated". On a
        # machine that does have gperf the tree above already carries one; on
        # one that does not, put the committed copy in so the case runs either
        # way and asserts the same thing.
        if not (d / "lumilang_words.c").exists():
            (d / "lumilang_words.c").write_text(
                (OUT / "lumilang_words.c").read_text())
        r = subprocess.run(me + ["--check", "--out", str(d)],
                           capture_output=True, text=True, env=env)
        want(r.returncode == 0,
             "a machine without gperf passes --check rather than calling the "
             "committed table stale")
        want("NOT checked" in (r.stdout + r.stderr),
             "and says which file it could not check, so a pass is not read "
             "as a full one")
        (d / "lumilang_words.c").unlink()

    print("\nlumilanggen selftest: %d failure(s)" % len(fails))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(
        description="Generate lumilang's word table, value tables and node-kind "
                    "tables from lumilang/lumilang.schema.json.")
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
                         "(default: panel/main/generated). Used by --selftest")
    A = ap.parse_args()

    global OUT
    if A.out:
        OUT = pathlib.Path(A.out)
    if A.selftest:
        return selftest()

    schema = json.loads(SCHEMA.read_text())
    files, (keys, vals, pats, vocabs) = build(schema)

    if A.check:
        # A SCRATCH directory, not OUT. `--check` must be able to run on a
        # read-only checkout and must never repair what it is inspecting.
        import tempfile
        with tempfile.TemporaryDirectory(prefix="lumilanggen-check-") as tmp:
            files, unchecked = with_tools(files, tmp)
        stale, skipped = do_check(OUT, files, unchecked)
        if stale:
            sys.exit("lumilanggen: STALE, regenerate with `python3 tools/lumilanggen.py`:\n  "
                     + "\n  ".join(stale))
        if skipped:
            print("lumilanggen: ok - committed output matches the schema, except "
                  + ", ".join(skipped) + ", which was NOT checked because its "
                  "generator is not installed here")
            return 0
        print("lumilanggen: ok - committed output matches the schema")
        return 0

    OUT.mkdir(parents=True, exist_ok=True)
    for name, text in files.items():
        (OUT / name).write_text(text)
    files, _ = with_tools(files, OUT)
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
