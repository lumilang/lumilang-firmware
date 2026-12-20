#!/usr/bin/env python3
"""keywordcheck - every word the LumiLang format defines is in an example and in a test. @req FMT-22

    python3 tools/keywordcheck.py check      against the committed baseline
    python3 tools/keywordcheck.py report     today's gaps, by kind
    python3 tools/keywordcheck.py record     rewrite the baseline: it may only shrink (--approve to grow it)
    python3 tools/keywordcheck.py selftest   prove each gap kind and each baseline rule can fail

WORDS. `names.json` and `lumilang.schema.json` (lumilang-tools/packages/lumilangcheck), read the way the
firmware's table is generated, through `tools/lumilanggen.py collect`: every KEY, and every (KEY, VALUE)
PAIR a key's vocabulary admits, the map `lumilang_value_id(key, word)` answers from. A value no key
admits (the six `when` size and shape names) is a key, and is held as one.

EXAMPLE. A LumiLang document of `lumilang/examples/` (an example's `<name>.lumi.json`) or of `lumilang/lib/` (a
`.json`); a state, a theme, a sequence and a manifest are not read. It uses a KEY when the key is a member of one of its objects, and a PAIR when a
member of that name holds the value as its string or as one of an array's strings. The member names
of a map whose names the author chooses (`classes`, `components`, `set`, ... as the schema states
them: additionalProperties under a free-name propertyNames) are not words of the format.

TESTED. The same reading of a test document or a test's source, over TEST_ROOTS: a `.json` under a
`fixtures`, `test` or `test_*` directory or named `test_*` or `*.lumi.json`; in a `.py`, `.c` or `.h`
source a quoted `"key": "value"` (JSON text, dict literal or C string), and in a `.mjs` or `.js` source
also a bare `key: "value"` of an object literal. A fuzz corpus's seed is input, not an assertion, and is
not read. That is the ACCEPTED side. The REFUSED side is `lumilang/test_vocabulary_refusal.py`: for every
key with a closed vocabulary it swaps the value in an example, or in a case of
`lumilang/fixtures/keyword_words.json`, for a word the schema does not define, and lumilangcheck must refuse the
document; a key with neither is exempt only while the baseline lists its missing example.

GATES. A gap is (a) a key no example uses, (b) a key no test names, (c) a pair neither an example nor a
test carries, (d) a value no example carries under any key that admits it, (e) a value no test does.
Today's gaps are `tools/keyword-baseline.json`: a gap not in it fails, a baselined gap
that is now closed fails until `record` removes it, and `record` refuses to add one without
`--approve` (a new word starts as a gap and closes in the PR that adds it).

Not judged: that a document is sensible, that a test asserts more about a word than that the document
it sits in is accepted, a word used only in an expression or a state message, and which context of
the schema a pair sits in (the vocabulary is the union the firmware reads). Exit 0 clean, 1 on a
regression, 2 when the tree could not be read.
"""
import argparse
import contextlib
import io
import json
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import lumilanggen  # noqa: E402  (collect() is the firmware's own key -> vocabulary reading)
from valuemigrate import FORMAT, NEVER  # noqa: E402  (the old read forms' own words)

BASELINE = ROOT / "tools" / "keyword-baseline.json"
EXAMPLE_ROOTS = ("lumilang/examples", "lumilang/lib")
TEST_ROOTS = ("lumilang", "lumilang-engine/host/test", "panel/test", "lumilang-tools/packages", "tools/lumilang-lsp",
              "tools/lumilang-xml", "docs", "mcp")
SOURCE_SUFFIXES = (".py", ".c", ".h", ".mjs", ".js")
SKIP_PARTS = ("node_modules", "vendor", "generated", "examples", "build", "dist")
SKIP_NAMES = ("names.json", "lumilang.schema.json", "package.json", "package-lock.json", "tsconfig.json")
TEST_DIRECTORIES = ("fixtures", "test", "test_trees")
# The words only an old read form has: a compare, a pick and a text part's digits (`step` a slider still reads). The
# panel refuses the form (FMT-29), so the schema's copy of them is no word of the format.
RETIRED = NEVER | (FORMAT - {"step"})
# Fewer files than this means a root went missing, not that the tree is clean (CI-14).
MINIMUM_FILES = 100

MEMBER = re.compile(r'(?:"([A-Za-z_$][A-Za-z0-9_-]*)"|(?<![\w$."])([A-Za-z_][A-Za-z0-9_]*))\s*:(?!:)\s*')
HELD = re.compile(r'"[^"\n]*"|\[\s*(?:"[^"\n]*"\s*,?\s*)+\]')   # a string, or an array of nothing but strings
STRING = re.compile(r'"([^"\n]*)"')


def words(schema_path=None):
    """(keys, pairs, free_maps): the words names.json and the schema define, as lumilanggen reads them."""
    schema = json.loads(Path(schema_path or lumilanggen.SCHEMA).read_text())
    keys, _, _, vocabularies, vocabulary_of, _, _, _ = lumilanggen.collect(schema)
    keys = [key for key in keys if key not in RETIRED]
    by_index = {index: signature for signature, index in vocabularies.items()}
    pairs = {(key, value) for key in keys if vocabulary_of[key] for value in by_index[vocabulary_of[key]][0]}
    return set(keys), pairs, free_name_maps(schema)


def closed_vocabularies(schema_path=None):
    """{key: values} for each key whose slot holds a closed list of words and no free-text pattern."""
    schema = json.loads(Path(schema_path or lumilanggen.SCHEMA).read_text())
    keys, _, _, vocabularies, vocabulary_of, classes_of, _, _ = lumilanggen.collect(schema)
    by_index = {index: signature for signature, index in vocabularies.items()}
    return {key: set(by_index[vocabulary_of[key]][0]) for key in keys
            if key not in RETIRED and vocabulary_of[key] and by_index[vocabulary_of[key]][0] and "LUMIC_NAME" not in classes_of[key]}


def resolve(schema, node):
    for _ in range(16):
        reference = node.get("$ref") if isinstance(node, dict) else None
        if not reference or not reference.startswith("#/"):
            break
        node = schema
        for part in reference[2:].split("/"):
            node = node[part]
    return node


def free_name_maps(schema):
    """Properties holding a map whose member names the author chooses: no word of the format."""
    found = set()

    def visit(node):
        if isinstance(node, dict):
            for name, sub in node.get("properties", {}).items():
                sub = resolve(schema, sub)
                if not isinstance(sub, dict) or "propertyNames" not in sub:
                    continue
                if isinstance(sub.get("additionalProperties"), dict) \
                        and "enum" not in resolve(schema, sub["propertyNames"]):
                    found.add(name)
            for child in node.values():
                visit(child)
        elif isinstance(node, list):
            for child in node:
                visit(child)

    visit(schema)
    return found


def read_document(node, free_maps, key_set, pair_set, names_are_free=False):
    """Add every member name, and every member name with a string it holds, of a parsed document."""
    if isinstance(node, dict):
        for name, value in node.items():
            if not names_are_free:
                key_set.add(name)
                strings = [value] if isinstance(value, str) else \
                    [item for item in value if isinstance(item, str)] if isinstance(value, list) else []
                pair_set.update((name, text) for text in strings)
            read_document(value, free_maps, key_set, pair_set, name in free_maps)
    elif isinstance(node, list):
        for item in node:
            read_document(item, free_maps, key_set, pair_set, False)


def read_source(text, bare_keys, key_set, pair_set):
    """Add the `key: "value"` members a source file's text holds (escaped and single quotes read as double)."""
    text = text.replace('\\"', '"').replace("'", '"')
    for match in MEMBER.finditer(text):
        quoted, bare = match.groups()
        if quoted is None and not bare_keys:
            continue
        name = quoted or bare
        key_set.add(name)
        held = HELD.match(text, match.end())
        pair_set.update((name, value) for value in STRING.findall(held.group(0) if held else ""))


def listed(root, base, suffixes, keep):
    if not root.is_dir():
        return []
    return sorted(path for path in root.rglob("*")
                  if path.is_file() and path.suffix in suffixes and keep(path.relative_to(base)))


def is_example(relative):
    """A LumiLang document: an example's `<name>.lumi.json`, or a `.json` of the library; never a state or a manifest."""
    if relative.name.endswith(".state.json") or relative.name in SKIP_NAMES:
        return False
    return relative.name.endswith(".lumi.json") or relative.parts[:2] == ("lumilang", "lib")


def is_test(relative):
    parts = relative.parts
    if any(part in SKIP_PARTS for part in parts) or relative.name in SKIP_NAMES:
        return False
    if "fuzz" in str(relative) and "seeds" in str(relative):
        return False
    in_test_directory = any(part in TEST_DIRECTORIES or part.startswith("test_") for part in parts[:-1])
    return relative.name.startswith("test_") or in_test_directory or relative.name.endswith(".lumi.json")


def example_documents(base=ROOT):
    """The files an example is read from."""
    return [path for root in EXAMPLE_ROOTS for path in listed(base / root, base, (".json",), is_example)]


def read_tree(free_maps, base=ROOT):
    """((example keys, pairs, files), (test keys, pairs, files)) read off disk under base."""
    example_keys, example_pairs, test_keys, test_pairs = set(), set(), set(), set()
    example_files = example_documents(base)
    for path in example_files:
        try:
            read_document(json.loads(path.read_text()), free_maps, example_keys, example_pairs)
        except ValueError as unreadable:
            print("keywordcheck: %s is not valid JSON, so no word can be read from it. Fix the file and run again."
                  % path.relative_to(base), file=sys.stderr)
            raise SystemExit(2) from unreadable
    test_files = [path for root in TEST_ROOTS
                  for path in listed(base / root, base, (".json",) + SOURCE_SUFFIXES, is_test)]
    for path in test_files:
        if path.suffix == ".json":
            try:
                read_document(json.loads(path.read_text()), free_maps, test_keys, test_pairs)
            except ValueError:
                continue    # a deliberately broken fixture holds no member to read
        else:
            read_source(path.read_text(errors="replace"), path.suffix in (".mjs", ".js"), test_keys, test_pairs)
    return (example_keys, example_pairs, example_files), (test_keys, test_pairs, test_files)


def gaps(keys, pairs, example_keys, example_pairs, test_keys, test_pairs):
    """The gap names: key:<k>:example, key:<k>:test, pair:<k>=<v> (neither an example nor a test), value:<v>:example|test."""
    found = {"key:%s:example" % key for key in keys - example_keys}
    found |= {"key:%s:test" % key for key in keys - test_keys}
    found |= {"pair:%s=%s" % pair for pair in pairs - example_pairs - test_pairs}
    values = {value for _, value in pairs}
    found |= {"value:%s:example" % value for value in values - {value for _, value in pairs & example_pairs}}
    found |= {"value:%s:test" % value for value in values - {value for _, value in pairs & test_pairs}}
    return found


def compare(found, baselined):
    """(new, closed): a gap not baselined fails, and so does a baselined gap that is closed."""
    return sorted(found - baselined), sorted(baselined - found)


def load_baseline(path=BASELINE):
    if not path.is_file():
        return None
    return set(json.loads(path.read_text())["gaps"])


def write_baseline(found, path=BASELINE):
    path.write_text(json.dumps({"_": "Words with no example or no test today; may only shrink "
                                "(tools/keywordcheck.py header).", "gaps": sorted(found)}, indent=1) + "\n")


def measure(base=ROOT, schema_path=None, minimum=MINIMUM_FILES):
    """(keys, pairs, gap names, (example file count, test file count)); exit 2 when a root is missing."""
    keys, pairs, free_maps = words(schema_path)
    (example_keys, example_pairs, example_files), (test_keys, test_pairs, test_files) = read_tree(free_maps, base)
    if min(len(example_files), len(test_files)) < minimum:
        print("keywordcheck: only %d example and %d test files read, so a root is missing. Initialise lumilang-tools and run again."
              % (len(example_files), len(test_files)), file=sys.stderr)
        raise SystemExit(2)
    return keys, pairs, gaps(keys, pairs, example_keys, example_pairs, test_keys, test_pairs), \
        (len(example_files), len(test_files))


def command_report(_):
    keys, pairs, found, (example_count, test_count) = measure()
    print("%d keys, %d (key, value) pairs; read %d example and %d test files"
          % (len(keys), len(pairs), example_count, test_count))
    for title, shown in (("keys with no example", ":example"), ("keys with no test", ":test")):
        names = sorted(gap[len("key:"):-len(shown)] for gap in found if gap.startswith("key:") and gap.endswith(shown))
        print("%s (%d): %s" % (title, len(names), " ".join(names)))
    for title, shown in (("values with no example", ":example"), ("values with no test", ":test")):
        names = sorted(gap[len("value:"):-len(shown)] for gap in found if gap.startswith("value:") and gap.endswith(shown))
        print("%s (%d): %s" % (title, len(names), " ".join(names)))
    names = sorted(gap[len("pair:"):] for gap in found if gap.startswith("pair:"))
    print("pairs with neither (%d): %s" % (len(names), " ".join(names)))
    return 0


def check_against(found, path):
    """Exit code of `check`: found gaps against the baseline file at path."""
    baselined = load_baseline(path)
    if baselined is None:
        print("keywordcheck: no %s; `record` writes one" % path.name)
        return 2
    new, closed = compare(found, baselined)
    for gap in new:
        print("keywordcheck: NEW GAP %s - give the word an example document and a test (header: EXAMPLE, TESTED)" % gap)
    for gap in closed:
        print("keywordcheck: CLOSED %s is still in the baseline - run `record` to remove it" % gap)
    print("keywordcheck: %d gaps, %d baselined, %d new, %d closed" % (len(found), len(baselined), len(new), len(closed)))
    return 1 if new or closed else 0


def record_to(found, path, approve):
    """Exit code of `record`: write found as the baseline at path; growing it needs approve."""
    baselined = load_baseline(path) or set()
    grown = sorted(found - baselined) if path.is_file() else []
    if grown and not approve:
        print("keywordcheck: record refuses to add %d gaps (first: %s); close them, or --approve with the cause "
              "named in the PR" % (len(grown), grown[0]))
        return 1
    write_baseline(found, path)
    print("keywordcheck: baseline %d -> %d gaps" % (len(baselined), len(found)))
    return 0


def command_check(_):
    return check_against(measure()[2], BASELINE)


def command_record(arguments):
    return record_to(measure()[2], BASELINE, arguments.approve)


SELFTEST_SCHEMA = {
    "properties": {"lumilang": {"const": 1}, "classes": {"type": "object", "additionalProperties": {"$ref": "#/$defs/style"},
                                                      "propertyNames": {"$ref": "#/$defs/names"}},
                   "root": {"$ref": "#/$defs/style"}},
    "$defs": {"names": {"type": "string", "pattern": "^[a-z][a-z0-9_]{0,23}$"},
              "style": {"type": "object", "properties": {"fill": {"enum": ["a", "b"]}, "span": {"type": "integer"}}}}}


def selftest_tree(base, example, test):
    """A scratch tree: a schema, one example document and one test document."""
    (base / "schema.json").write_text(json.dumps(SELFTEST_SCHEMA))
    for root, name, text in (("lumilang/examples/one", "one.lumi.json", example), ("lumilang/fixtures", "test_one.json", test)):
        (base / root).mkdir(parents=True, exist_ok=True)
        (base / root / name).write_text(json.dumps(text))
    return base / "schema.json"


def command_selftest(_):
    assert free_name_maps(SELFTEST_SCHEMA) == {"classes"}, "a free-name map is found from the schema"
    key_set, pair_set = set(), set()
    read_document({"classes": {"fill": {"color": "accent", "tags": ["a", "b"]}}, "mode": "relative"},
                  {"classes"}, key_set, pair_set)
    assert "fill" not in key_set and {"classes", "color", "mode"} <= key_set, "a chosen name is no word"
    assert ("color", "accent") in pair_set and ("tags", "b") in pair_set and ("mode", "relative") in pair_set
    key_set, pair_set = set(), set()
    read_source('x = {"drag": {"mode": \'relative\'}}; \\"fill\\": \\"accent\\"; bare: "no"', False, key_set, pair_set)
    assert ("mode", "relative") in pair_set and ("fill", "accent") in pair_set, "python, escaped json"
    assert "bare" not in key_set, "a bare key is read in JavaScript only"
    key_set, pair_set = set(), set()
    read_source('const box = { fill: "accent", past: ["a", "b"], kids: [{ on: "x" }], on: 1 };', True, key_set, pair_set)
    assert ("fill", "accent") in pair_set and ("past", "b") in pair_set and "on" in key_set, "javascript"
    assert ("kids", "x") not in pair_set and ("on", "x") in pair_set, "an array of objects holds no string"
    keys, pairs = {"a", "b", "c"}, {("a", "x"), ("b", "y"), ("c", "z")}
    assert gaps(keys, pairs, keys, pairs, keys, pairs) == set(), "everything held is no gap"
    found = gaps(keys, pairs, {"a", "b"}, {("a", "x"), ("b", "y")}, {"a", "c"}, {("c", "z"), ("d", "y")})
    assert found == {"key:c:example", "key:b:test", "value:z:example", "value:x:test", "value:y:test"}, found
    found = gaps(keys, pairs, keys, {("a", "x")}, keys, {("c", "z")})
    assert "pair:b=y" in found and "pair:a=x" not in found, "a pair neither side carries is a gap"
    assert compare({"p"}, set()) == (["p"], []), "a new gap fails"
    assert compare(set(), {"p"}) == ([], ["p"]), "a closed baselined gap fails until recorded"
    assert compare({"p"}, {"p"}) == ([], []), "a held gap passes"
    with tempfile.TemporaryDirectory() as scratch:
        base = Path(scratch)
        schema = selftest_tree(base, {"lumilang": 1, "root": {"fill": "a", "span": 1}},
                               {"lumilang": 1, "root": {"fill": "a"}})
        measured = measure(base, schema, minimum=1)
        assert measured[2] == {"key:classes:example", "key:classes:test", "key:span:test", "pair:fill=b",
                               "value:b:example", "value:b:test"}, measured[2]
        (base / "lumilang/examples/one/one.lumi.json").unlink()
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                measure(base, schema, minimum=1)
            raise AssertionError("a tree with no example must not read as clean")
        except SystemExit as stopped:
            assert stopped.code == 2, "no example file is exit 2, not a pass"
        baseline = base / "baseline.json"
        with contextlib.redirect_stdout(io.StringIO()):
            assert check_against({"p"}, baseline) == 2, "no baseline is exit 2, not a pass"
            assert record_to({"p"}, baseline, False) == 0 and load_baseline(baseline) == {"p"}, "the first record writes"
            assert check_against({"p"}, baseline) == 0, "a held gap passes"
            assert check_against({"p", "q"}, baseline) == 1, "a new gap is exit 1"
            assert check_against(set(), baseline) == 1, "a closed baselined gap is exit 1"
            assert record_to({"p", "q"}, baseline, False) == 1 and load_baseline(baseline) == {"p"}, \
                "record refuses to grow the baseline and leaves it as it was"
            assert record_to({"p", "q"}, baseline, True) == 0 and load_baseline(baseline) == {"p", "q"}, "--approve grows it"
            assert record_to({"q"}, baseline, False) == 0 and load_baseline(baseline) == {"q"}, "record shrinks it"
        (base / "lumilang/examples/one/one.lumi.json").write_text("{")
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                measure(base, schema, minimum=1)
            raise AssertionError("an example that is not JSON must not read as clean")
        except SystemExit as stopped:
            assert stopped.code == 2, "a malformed example is exit 2"
    print("keywordcheck: selftest ok")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    for name, function in (("check", command_check), ("report", command_report), ("record", command_record),
                           ("selftest", command_selftest)):
        command = sub.add_parser(name)
        command.set_defaults(function=function)
        if name == "record":
            command.add_argument("--approve", action="store_true")
    arguments = parser.parse_args()
    return arguments.function(arguments)


if __name__ == "__main__":
    sys.exit(main())
