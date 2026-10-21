#!/usr/bin/env python3
"""namecheck - a name this diff introduces is made of whole words, or says why not.

    python3 tools/namecheck.py check [--base REF]  names declared on lines the
                                      diff adds, against the merge base
    python3 tools/namecheck.py report [--top N]    the same scan over the whole
                                      tree, counted, never failing
    python3 tools/namecheck.py explain NAME...     how NAME splits and which
                                      parts are unknown
    python3 tools/namecheck.py selftest            prove it fires and stays quiet

Root `CLAUDE.md`, "Names are whole words". A declared name (function,
variable, parameter, field, macro, class; C, Python, JavaScript) is split at
`_` and camelCase boundaries; every part must be a word of `name-words.txt`
(English the repo's own prose uses) or of `name-english.txt` (the common core of
SCOWL/ESDB, 4+ letters, minus ABBREVIATION_LIKE, the words this tree uses as shortenings), an entry of `name-vocabulary.txt`
(accepted acronyms, a reason each), or a plain inflection, prefix form or
two-word compound of those. Loop variables are names too (`pin_index`,
`row`); only `_` is bare. A trailing
`# namecheck: ok <reason>` (`//` in C and JS) excepts one line; every use is
counted and printed. A line the diff adds whose text it removes elsewhere (code
moved between or within files) is not judged. `check` reports one diagnostic per file and name (the first
line, with how many more declarations it covers).

A name over its word limit (locals and parameters 3, fields and file scope 4,
functions, macros and classes 6, tests 12) is flagged too. Only the declaration
is judged, so calling an existing `bfp_run` does not fail and external API (ESP-IDF, LVGL, libc) is never ours to rename. Not judged:
whether the name means anything, YAML keys, and wire names (a spec governs
those; they sit in the vocabulary).

`check` is advisory while ENFORCING is False: it prints findings and exits 0;
with ENFORCING True it exits 1 on a finding. Either way it exits 2 when it could
not run (no merge base, unreadable vocabulary, unparsable Python): a check that
cannot run is a failure, not a pass. @req CI-30
"""

import argparse
import ast
import collections
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORD_FILE = ROOT / "tools" / "name-words.txt"
VOCABULARY_FILE = ROOT / "tools" / "name-vocabulary.txt"
ENGLISH_FILE = ROOT / "tools" / "name-english.txt"
# English words that name-english.txt carries but that this tree uses mostly as shortenings
# (counted over declared names), so the baseline must not excuse them; each with what it shortens.
ABBREVIATION_LIKE = {
    "sock": "socket (29)",
    "prop": "property (26)", "arch": "architecture (10)", "sect": "section (3)",
    "thresh": "threshold", "equip": "equipment", "transact": "transaction",
    "temp": "temperature or temporary", "spec": "specification (140)", "conn": "connection",
    "auth": "authentication", "repo": "repository", "init": "initialise",
    "config": "configuration", "sync": "synchronise", "stat": "statistics or status",
    "prof": "profile", "exec": "execute", "trig": "trigger or trigonometry",
}

# commentcheck.py's SKIP plus what is not ours: stub headers that mimic ESP-IDF.
SKIP = (
    "managed_components/", "/build/", "node_modules/", "lumilang/engine/theme/",
    "plugin/host/render/hidpi/fonts/", "lumilang/engine/generated/", "panel/main/images/",
    "/stubs/", "_stub/", "probe/test/host/idf/", ".min.", "/testdata/", "/captures/",
)
NATIVE_EXTENSIONS = (".c", ".h", ".inc")
PYTHON_EXTENSIONS = (".py",)
JAVASCRIPT_EXTENSIONS = (".js", ".mjs")
EXCEPTION_COMMENT = re.compile(r"(?:#|//)\s*namecheck:\s*ok\b[ \t]*(.*)")
PREFIXES = ("un", "re", "non", "pre", "over", "under", "sub", "out")
# Words per name (parts split at _ and camelCase) by scope; see QUALITY-GATES.md for the data.
WORD_LIMITS = {"local": 3, "member": 4, "callable": 6}
# A test is named as a sentence in this tree (p99 of 10 words), so test files get their own limit.
TEST_CALLABLE_LIMIT = 12
# Inline PR comments per run; the rest is one pointer line plus the step summary.
MAX_DIAGNOSTICS = 50
# One switch: False prints findings and exits 0 (advisory); True fails the build on a finding.
ENFORCING = False
# A chip or protocol part number, one chunk: letters and 3+ digits (xpt2046, sha256, dis03024h);
# letters, 1-4 digits, one letter, up to 3 digits (gc9a01, chsc6x, sht3x, esp32c3); a board code
# of 3-4 digits, 1-2 letters, 2-3 digits (4848s040). `pass2`, `s3` and `abc` stay words to judge.
PART_NUMBER = re.compile(r"[a-z]{2,5}\d{3,}[a-z]?|[a-z]{2,5}\d{1,4}[a-z]\d{0,3}|\d{3,4}[a-z]{1,2}\d{2,3}[a-z]?")


# A word part keeps the digits that follow it (`s3`, `bfp2`), so a finding names what the reader sees;
# digits before a lone d stay apart, since 2d / 3d is a term of its own (`shapes2d`, `scene3d`).
_DIGITS = r"(?:\d+(?![dD](?![a-zA-Z])))?"
PART = re.compile(r"\d+[dD](?![a-zA-Z])|[A-Z]+(?![a-z])" + _DIGITS + r"|[A-Z]?[a-z]+" + _DIGITS + r"|\d+")
DIMENSION = re.compile(r"[23][dD]")
# A file that says in its first lines that a tool wrote it (lumilang_msgs.h, board_hold.h).
GENERATED = re.compile(r"\bgenerated (?:by|with)\b|do not edit|@generated", re.IGNORECASE)


class CannotRun(Exception):
    """Exit 2: the check could not judge, which is not a pass."""


def read_vocabulary(path):
    """{term: reason} from `term  # reason` lines; a line with no reason is an error."""
    entries = {}
    for number, line in enumerate(path.read_text().splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        term, _, reason = line.partition("#")
        if not term.strip() or len(reason.strip()) < 3:
            raise CannotRun(f"{path.name}:{number}: an entry is `term  # reason`, reason required")
        entries[term.strip()] = reason.strip()
    return entries


def read_words(path):
    """The words of a one-per-line file, `#` lines skipped."""
    lines = (line.strip() for line in path.read_text().splitlines())
    return {word for word in lines if word and not word.startswith("#")}


class WordList:
    def __init__(self, words=None, vocabulary=None):
        if words is None:
            words = read_words(WORD_FILE) | (read_words(ENGLISH_FILE) - set(ABBREVIATION_LIKE))
        self.words = words
        self.vocabulary = read_vocabulary(VOCABULARY_FILE) if vocabulary is None else vocabulary
        self.terms = {term for term in self.vocabulary if not term.startswith("=")}
        self.exact = {term[1:] for term in self.vocabulary
                      if term.startswith("=") and not term.endswith("*")}
        self.prefixes = tuple(term[1:-1] for term in self.vocabulary
                              if term.startswith("=") and term.endswith("*"))

    def _stems(self, part):
        yield part
        for suffix, replacement in (("s", ""), ("es", ""), ("ies", "y"), ("ed", ""), ("ed", "e"),
                                    ("d", ""), ("ing", ""), ("ing", "e"), ("er", ""), ("ers", ""),
                                    ("ly", ""), ("ness", "")):
            if part.endswith(suffix) and len(part) - len(suffix) >= 3:
                stem = part[: len(part) - len(suffix)] + replacement
                yield stem
                if len(stem) > 3 and stem[-1] == stem[-2]:  # stopped -> stop
                    yield stem[:-1]

    def _word(self, part):
        return any(stem in self.words or stem in self.terms for stem in self._stems(part))

    def known(self, part):
        """A word, an accepted term, an inflection of one, or two whole words run together."""
        part = part.lower()
        if self._word(part):
            return True
        for prefix in PREFIXES:  # unmanaged, rematch, nonzero
            rest = part[len(prefix):]
            if part.startswith(prefix) and len(rest) >= 3 and self._word(rest):
                return True
        return any(self._word(part[:cut]) and self._word(part[cut:])
                   for cut in range(3, len(part) - 2))

    def word_count(self, name, language="c"):
        """How many words `name` has: parts split at `_` and camelCase, digits not counted."""
        if (name in self.exact or name.startswith(self.prefixes)
                or (name.startswith("__") and name.endswith("__"))):
            return 0
        core = name.strip("_")
        if language == "c":
            core = re.sub(r"^[sg]_", "", core)
            core = re.sub(r"_t$", "", core)
        return sum(1 for chunk in core.split("_")
                   for part in re.findall(r"[A-Z]+(?![a-z])|[A-Z]?[a-z]+", chunk))

    def unknown_parts(self, name, language="c"):
        """The parts of `name` no word or vocabulary entry accounts for (`_` has none)."""
        if (name in self.exact or name.startswith(self.prefixes)
                or (name.startswith("__") and name.endswith("__"))):
            return []
        core = name.strip("_")
        if language == "c":
            core = re.sub(r"^[sg]_", "", core)
            core = re.sub(r"_t$", "", core)
        unknown = []
        for chunk in filter(None, core.split("_")):
            if self.known(chunk) or PART_NUMBER.fullmatch(chunk.lower()):  # i2c, sha256, xpt2046
                continue
            for part in PART.findall(chunk):
                word = part.rstrip("0123456789")
                if not word or DIMENSION.fullmatch(part):  # a number, or 2d / 3d
                    continue
                if word.lower() == "a" and "_" in core:  # the article, as in a_tap_wins; never a bare name
                    continue
                if not self.known(word):
                    unknown.append(part.lower())  # with its digits: `s3`, not a bare `s`
        return unknown


# --- masking: strings and comments blanked, line structure kept ----------------

def blank(text):
    return re.sub(r"[^\n]", " ", text)


def string_end(text, position, quote):
    end, size = position + 1, len(text)
    while end < size and text[end] != quote and (quote == "`" or text[end] != "\n"):
        end += 2 if text[end] == "\\" else 1
    return min(end + 1, size)


def masked_span(text, position, language):
    """(replacement, end) when a comment or string starts at `position`, else None."""
    python = language == "python"
    if text.startswith("#" if python else "//", position):
        end = text.find("\n", position)
        end = len(text) if end < 0 else end
        return " " * (end - position), end
    opener = ('"""', "'''") if python else ("/*",)
    if text.startswith(opener, position):
        closer = text[position:position + 3] if python else "*/"
        end = text.find(closer, position + len(closer))
        end = len(text) if end < 0 else end + len(closer)
        return blank(text[position:end]), end
    if text[position] in "\"'" or (language == "javascript" and text[position] == "`"):
        end = string_end(text, position, text[position])
        return text[position] + blank(text[position + 1:end - 1]) + text[position], end
    return None


def mask(text, language):
    """`text` with comments and string contents replaced by spaces, newlines kept."""
    pieces, position = [], 0
    while position < len(text):
        span = masked_span(text, position, language)
        if span:
            pieces.append(span[0])
            position = span[1]
        else:
            pieces.append(text[position])
            position += 1
    return "".join(pieces)


# --- declarations: (line, name, scope) per language ---------------------

NATIVE_KEYWORDS = {"return", "else", "goto", "case", "sizeof", "if", "while", "for", "switch", "do",
                   "break", "continue", "typedef", "defined", "default", "new", "delete", "throw"}
NATIVE_DECLARATION = re.compile(r"(?<![\w.>])[A-Za-z_]\w*(?:\s*\*+\s*|\s+)([A-Za-z_]\w*)\s*(?=[(=;,\[)])")
NATIVE_OTHER_FORMS = (re.compile(r"^\s*#\s*define\s+(\w+)"),
                      re.compile(r"\(\s*\*\s*(\w+)\s*\)\s*\("),
                      re.compile(r"^\s*\}\s*(\w+)\s*[;,]"),
                      re.compile(r"\b(?:struct|enum|union)\s+(\w+)\s*\{"))
# After one of these the match is an expression (`a = b * c;`), not a declaration.
NOT_DECLARATION_AFTER = "=+-/%&|<>!?^~*:"
PREPROCESSOR_SKIP = re.compile(r"\s*#\s*(include|if|ifdef|ifndef|elif|undef|pragma|error)\b")


def block_kind(line_before):
    """`struct` when the `{` that follows opens a struct or union body, else `block`."""
    return "struct" if re.search(r"\b(?:struct|union)\b[^;{}]*$", line_before) else "block"


def native_scope(stack, depth, followed_by):
    if followed_by == "(" and depth == 0 and "block" not in stack:
        return "callable"
    if depth > 0:
        return "local"  # a parameter, or an argument expression
    if (stack and stack[-1] == "struct") or "block" not in stack:
        return "member"
    return "local"


def native_matches(line, number, stack, depth):
    """(line, name, scope) for the declarations on one masked line."""
    define = NATIVE_OTHER_FORMS[0].match(line)
    if define:
        yield number, define.group(1), "callable"
    for pattern in NATIVE_OTHER_FORMS[1:]:
        scope = "member" if pattern is NATIVE_OTHER_FORMS[1] else "callable"
        for found in pattern.finditer(line):
            yield number, found.group(1), scope
    for found in NATIVE_DECLARATION.finditer(line):
        type_word = line[found.start():found.start(1)].split()[0].rstrip("*")
        before = line[:found.start()].rstrip()
        name = found.group(1)
        if (type_word in NATIVE_KEYWORDS or name in NATIVE_KEYWORDS or name in {"const", "unsigned"}
                or (before and (before[-1] in NOT_DECLARATION_AFTER
                                or before.split()[-1] in NATIVE_KEYWORDS))):
            continue
        open_here = depth + line[:found.start()].count("(") - line[:found.start()].count(")")
        yield number, name, native_scope(stack, open_here, line[found.end():found.end() + 1])


def native_declarations(masked_lines):
    """(line, name, scope) with scope callable, member (field, file scope) or local."""
    stack, depth = [], 0
    for number, line in enumerate(masked_lines, 1):
        if not PREPROCESSOR_SKIP.match(line):
            yield from native_matches(line, number, stack, depth)
        for position, character in enumerate(line):
            if character == "{":
                stack.append(block_kind(line[:position]))
            elif character == "}" and stack:
                stack.pop()
        depth = max(0, depth + line.count("(") - line.count(")"))


JAVASCRIPT_KEYWORDS = {"if", "for", "while", "switch", "catch", "function", "return", "with", "super"}
# (pattern, scope); "binding" is a member at file scope and local inside a body.
JAVASCRIPT_BINDINGS = ((re.compile(r"\bfunction\*?\s+(\w+)"), "callable"),
                       (re.compile(r"\b(?:const|let|var)\s+(\w+)"), "binding"),
                       (re.compile(r"\bclass\s+(\w+)"), "callable"),
                       (re.compile(r"\bcatch\s*\(\s*(\w+)"), "local"),
                       (re.compile(r"\bthis\.(\w+)\s*=(?!=)"), "member"),
                       (re.compile(r"^\s*(?:(?:static|async|get|set)\s+)*(\w+)\s*\([^)]*\)\s*\{"), "callable"))
JAVASCRIPT_PARAMETER_LISTS = (re.compile(r"\bfunction\*?\s*\w*\s*\(([^)]*)\)"),
                              re.compile(r"\(([^()]*)\)\s*=>"),
                              re.compile(r"^\s*(?:(?:static|async|get|set)\s+)*\w+\s*\(([^)]*)\)\s*\{"))
JAVASCRIPT_DESTRUCTURING = re.compile(r"\b(?:const|let|var)\s*[{\[]([^}\]]*)[}\]]")


def javascript_listed_names(listing):
    for item in listing.split(","):
        item = item.split("=")[0].split(":")[-1].strip().lstrip(".").strip("{}[] ")
        if re.fullmatch(r"[A-Za-z_$][\w$]*", item):
            yield item


def javascript_declarations(masked_lines):
    """(line, name, scope) with scope callable, member or local."""
    for number, line in enumerate(masked_lines, 1):
        names = {}
        top_level = not line[:1].isspace()
        for pattern, scope in JAVASCRIPT_BINDINGS:
            found = pattern.search(line)
            if found and found.group(1) not in JAVASCRIPT_KEYWORDS:
                names.setdefault(found.group(1), ("member" if top_level else "local") if scope == "binding" else scope)
        for pattern in JAVASCRIPT_PARAMETER_LISTS:
            found = pattern.search(line)
            if found:
                names.update((name, "local") for name in javascript_listed_names(found.group(1)))
        names.update((found.group(1), "local") for found in re.finditer(r"(?<![\w.)\]])(\w+)\s*=>", line))
        for found in JAVASCRIPT_DESTRUCTURING.finditer(line):
            names.update((name, "member" if top_level else "local") for name in javascript_listed_names(found.group(1)))
        for name, scope in names.items():
            yield number, name, scope


def python_declared(node, module_level):
    """(line, name, scope) when `node` declares a name, else None."""
    if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
        return node.lineno, node.name, "callable"
    if isinstance(node, ast.arg):
        return node.lineno, node.arg, "local"
    if isinstance(node, ast.Name) and isinstance(node.ctx, ast.Store):
        return node.lineno, node.id, "member" if id(node) in module_level else "local"
    if (isinstance(node, ast.Attribute) and isinstance(node.ctx, ast.Store)
            and isinstance(node.value, ast.Name) and node.value.id in ("self", "cls")):
        return node.lineno, node.attr, "member"
    if isinstance(node, ast.alias) and node.asname:
        return node.lineno, node.asname, "local"
    if isinstance(node, ast.ExceptHandler) and node.name:
        return node.lineno, node.name, "local"
    return None


def python_declarations(text, path):
    try:
        tree = ast.parse(text, path)
    except SyntaxError as error:
        raise CannotRun(f"{path}:{error.lineno}: does not parse: {error.msg}") from None
    module_level = {id(name) for statement in tree.body if isinstance(statement, (ast.Assign, ast.AnnAssign))
                    for target in (statement.targets if isinstance(statement, ast.Assign) else [statement.target])
                    for name in ast.walk(target)}
    declared = (python_declared(node, module_level) for node in ast.walk(tree))
    return [found for found in declared if found]


def declarations(path, text):
    """(language, [(line, name, scope)]) for every name `text` declares."""
    suffix = Path(path).suffix
    if suffix in PYTHON_EXTENSIONS:
        return "python", python_declarations(text, path)
    language = "javascript" if suffix in JAVASCRIPT_EXTENSIONS else "c"
    masked = mask(text, language).split("\n")
    finder = javascript_declarations if language == "javascript" else native_declarations
    return language, list(finder(masked))


def is_test_path(path):
    return Path(path).name.startswith("test") or "/test/" in "/" + path


def judge(word_list, path, text, only_lines=None):
    """(findings, exceptions): findings are (line, name, unknown parts, (words, limit) or None)."""
    if GENERATED.search("\n".join(text.split("\n", 5)[:5])):
        return [], []  # a generator's output: its names are the generator's to choose
    language, found = declarations(path, text)
    source = text.split("\n")
    findings, exceptions, seen = [], [], set()
    for number, name, scope in found:
        if only_lines is not None and number not in only_lines:
            continue
        unknown = word_list.unknown_parts(name, language)
        words = word_list.word_count(name, language)
        limit = TEST_CALLABLE_LIMIT if scope == "callable" and is_test_path(path) else WORD_LIMITS[scope]
        too_long = (words, limit, scope) if words > limit else None
        if not (unknown or too_long) or (number, name) in seen:
            continue
        seen.add((number, name))
        excepted = EXCEPTION_COMMENT.search(source[number - 1]) if number <= len(source) else None
        if excepted:
            if len(excepted.group(1).strip()) < 3:
                findings.append((number, name, ["(exception without a reason)"], None))
            else:
                exceptions.append((number, name, excepted.group(1).strip()))
            continue
        findings.append((number, name, unknown, too_long))
    return findings, exceptions


# --- git -----------------------------------------------------------------------

def git(*arguments):
    result = subprocess.run(["git", "-C", str(ROOT), *arguments], capture_output=True, text=True)
    if result.returncode:
        detail = result.stderr.strip() or f"exit {result.returncode}"
        raise CannotRun(f"git {' '.join(arguments)}: {detail}")
    return result.stdout


def in_scope(path):
    extensions = NATIVE_EXTENSIONS + PYTHON_EXTENSIONS + JAVASCRIPT_EXTENSIONS
    return (path.endswith(extensions) and not any(part in "/" + path for part in SKIP)
            and (ROOT / path).is_file())


def merge_base(reference):
    if reference:
        return git("rev-parse", reference).strip()
    head = git("rev-parse", "HEAD").strip()
    for candidate in ("origin/main", "main"):
        try:
            base = git("merge-base", "HEAD", candidate).strip()
        except CannotRun:
            continue
        # On a clean main the commit just pushed is the one to judge.
        if base == head and not git("status", "--porcelain", "--untracked-files=no").strip():
            try:
                return git("rev-parse", "--verify", "HEAD^").strip()
            except CannotRun:
                print("namecheck: HEAD has no parent here (a shallow clone with no commit of its own), "
                      "so there is nothing to grade", file=sys.stderr)
                return head
        return base
    raise CannotRun("no merge base: neither origin/main nor main resolves (give --base REF)")


def parse_diff(text):
    """({path: {line number: stripped text}} added, Counter of stripped removed texts)."""
    added, removed, path, number, header = {}, collections.Counter(), None, 0, True
    for line in text.splitlines():
        if line.startswith("diff --git"):
            header = True
        elif header and line.startswith("+++ "):
            path = line[6:] if line.startswith("+++ b/") else None
        elif line.startswith("@@"):
            header = False
            hunk = re.match(r"@@ -\S+ \+(\d+)(?:,\d+)? @@", line)
            number = int(hunk.group(1)) if hunk else 0
        elif header:
            continue
        elif line.startswith("+") and path:
            added.setdefault(path, {})[number] = line[1:].strip()
            number += 1
        elif line.startswith("-"):
            removed[line[1:].strip()] += 1
    return added, removed


def added_lines(base):
    """{path: set(line numbers)} the working tree adds to `base`, minus moved lines.

    A line whose stripped text is also removed elsewhere in the same diff (a block moved
    between files or within one) is not introduced, so it is not judged. The match is on
    identical text, one removed line excusing one added line; an edited line is still judged."""
    added, removed = parse_diff(git("diff", "-U0", "--no-color", base))  # deleted files too: they are move sources
    kept = {}
    for path in sorted(added):
        for number, text in sorted(added[path].items()):
            if text and removed[text] > 0:
                removed[text] -= 1
            else:
                kept.setdefault(path, set()).add(number)
    return kept


def new_file_problems(word_list, base):
    """A new file named with an unknown part, e.g. `bfp_core.c`."""
    problems = []
    for path in filter(None, git("diff", "--name-only", "--diff-filter=AR", base).split("\n")):
        if in_scope(path):
            unknown = word_list.unknown_parts(re.sub(r"[-.]", "_", Path(path).stem), language="python")
            if unknown:
                problems.append((path, unknown))
    return problems


# --- commands ------------------------------------------------------------------

def column_of(source_line, name):
    found = re.search(rf"(?<![\w$]){re.escape(name)}(?![\w$])", source_line)
    return found.start() + 1 if found else 1


def diagnostics(violations, file_problems):
    """[(path, line, column, message)] in file order, one per problem and per (file, name)."""
    groups = {}
    for path, number, name, unknown, too_long, column in violations:
        groups.setdefault((path, name, tuple(unknown), too_long), []).append((number, column))
    found = []
    for (path, name, unknown, too_long), places in groups.items():
        number, column = min(places)
        more = len(places) - 1
        also = f" (also on {more} more line{'s' if more > 1 else ''})" if more else ""
        if unknown:
            parts = ", ".join(f"`{part}`" for part in unknown)
            found.append((path, number, column, f"`{name}` has {parts}: write the whole word{also}"))
        if too_long:
            words, limit, scope = too_long
            found.append((path, number, column, f"`{name}` has {words} words, over {limit} for a {scope} name: "
                          f"drop words that repeat its type, file or enclosing function (never shorten a word){also}"))
    for path, unknown in file_problems:
        parts = ", ".join(f"`{part}`" for part in unknown)
        found.append((path, 1, 1, f"new file name has {parts}: write the whole word"))
    return sorted(found, key=lambda item: item[:3])


def rdjson(found, limit):
    """reviewdog Diagnostic Format; severity WARNING while advisory, ERROR when ENFORCING."""
    severity = "ERROR" if ENFORCING else "WARNING"
    shown = [{"message": message, "severity": severity, "code": {"value": "namecheck"},
              "location": {"path": path, "range": {"start": {"line": line, "column": column}}}}
             for path, line, column, message in found[:limit]]
    if len(found) > limit:
        path, line, column, _ = found[limit]
        shown.append({"message": f"{len(found) - limit} more namecheck findings: see the job's step summary",
                      "severity": severity, "code": {"value": "namecheck"},
                      "location": {"path": path, "range": {"start": {"line": line, "column": column}}}})
    return json.dumps({"source": {"name": "namecheck"}, "severity": severity, "diagnostics": shown}, indent=1)


def write_step_summary(summary, found, limit):
    target = os.environ.get("GITHUB_STEP_SUMMARY")
    if not target:
        return
    with open(target, "a") as handle:
        handle.write(f"{summary}\n")
        for path, line, column, message in found[limit:limit + 200]:
            handle.write(f"- `{path}:{line}:{column}` {message}\n")


def collect_findings(word_list, lines):
    """(violations, exceptions, files, line_count) over the added lines of every in-scope file."""
    violations, used_exceptions, files, line_count = [], [], 0, 0
    for path, wanted in sorted(lines.items()):
        if not in_scope(path):
            continue
        files += 1
        line_count += len(wanted)
        text = (ROOT / path).read_text(errors="replace")
        source = text.split("\n")
        findings, exceptions = judge(word_list, path, text, wanted)
        violations += [(path, *finding, column_of(source[finding[0] - 1], finding[1])) for finding in findings]
        used_exceptions += [(path, *exception) for exception in exceptions]
    return violations, used_exceptions, files, line_count


def command_check(arguments):
    word_list = WordList()
    base = merge_base(arguments.base)
    violations, used_exceptions, files, line_count = collect_findings(word_list, added_lines(base))
    file_problems = new_file_problems(word_list, base)
    found = diagnostics(violations, file_problems)
    summary = f"namecheck: {len(found)} finding(s), {len(used_exceptions)} exception(s)"
    summary += "" if ENFORCING else " - advisory: exit 0 (flip ENFORCING in tools/namecheck.py to fail)"
    report = [f"namecheck: {files} files, {line_count} added lines, base {base[:9]}"]
    report += [f"{path}:{line}:{column}: {message}" for path, line, column, message in found]
    report += [f"namecheck: {len(used_exceptions)} exception(s) used"]
    report += [f"  {path}:{number}: `{name}` -- {reason}" for path, number, name, reason in used_exceptions]
    report += [summary]
    if found:
        report += ["An accepted acronym goes in tools/name-vocabulary.txt with a reason, in this PR; "
                   "a name an external API dictates takes `# namecheck: ok <reason>`."]
    if arguments.format == "rdjson":
        print(rdjson(found, arguments.max_diagnostics))
        print("\n".join(report), file=sys.stderr)
    else:
        print("\n".join(report))
    write_step_summary(summary, found, arguments.max_diagnostics)
    return 1 if found and ENFORCING else 0


def tree_scan(word_list):
    """[(path, line, name, unknown)] over every tracked in-scope file."""
    found = []
    for path in git("ls-files").split("\n"):
        if in_scope(path):
            try:
                findings, _ = judge(word_list, path, (ROOT / path).read_text(errors="replace"))
            except CannotRun:
                continue  # a report counts what parses; `check` is the one that refuses
            found += [(path, *finding) for finding in findings]
    return found


def command_report(arguments):
    found = tree_scan(WordList())
    by_directory = collections.Counter("/".join(path.split("/")[:2]) for path, *_ in found)
    by_part, examples = collections.Counter(), collections.defaultdict(list)
    for path, _, _, unknown, _ in found:
        for part in unknown:
            by_part[part] += 1
            if path not in examples[part] and len(examples[part]) < 2:
                examples[part].append(path)
    longer = [(part, count) for part, count in by_part.most_common() if len(part) > 1]
    single = sum(count for part, count in by_part.items() if len(part) == 1)
    print(f"namecheck report: {len(found)} declared names with an unknown part "
          f"({len({(path, name) for path, _, name, *_ in found})} distinct per file); "
          f"{single} single-letter parts, {len(longer)} distinct longer parts")
    print("\nby directory (two levels)")
    for directory, count in by_directory.most_common(arguments.top):
        print(f"  {count:6d}  {directory}")
    print(f"\ntop {arguments.top} unknown parts of two or more letters")
    for part, count in longer[:arguments.top]:
        print(f"  {count:6d}  {part:14s} {', '.join(examples[part])}")
    return 0


def command_explain(arguments):
    word_list = WordList()
    for name in arguments.names:
        unknown = word_list.unknown_parts(name, language="c")
        print(f"{name}: " + (f"unknown {unknown}" if unknown else "ok"))
    return 0


def selftest_names(word_list, expect):
    expect("bfp is unknown", word_list.unknown_parts("bfp_run"), ["bfp"])
    expect("board_fingerprint is whole", word_list.unknown_parts("board_fingerprint_run"), [])
    expect("camelCase split", word_list.unknown_parts("boardFp"), ["fp"])
    expect("inflection", word_list.unknown_parts("pins_owned"), [])
    expect("compound", word_list.unknown_parts("framebuffer"), [])
    expect("acronym with reason", word_list.unknown_parts("mqtt_url"), [])
    expect("digits in a chunk", word_list.unknown_parts("i2c_bus_2"), [])
    expect("static prefix and type suffix (C)", word_list.unknown_parts("s_record_t"), [])
    expect("shortenings are refused", sorted(word_list.unknown_parts("cfg_buf_len")), ["buf", "cfg", "len"])
    expect("loop index is a shortcut", word_list.unknown_parts("pin_index_i"), ["i"])
    expect("a part keeps its digits in the finding", word_list.unknown_parts("s3_row_mark"), ["s3"])
    expect("2d and 3d are terms", word_list.unknown_parts("shapes2d_scene3d"), [])
    generated = "/* GENERATED by tools/x.py. DO NOT EDIT. */\nint qq_zz = 1;\n"
    expect("a generated file is not judged", judge(word_list, "g.c", generated)[0], [])
    expect("a hand-written file is", [finding[1] for finding in judge(word_list, "h.c", generated.split("\n", 1)[1])[0]], ["qq_zz"])
    expect("a bare counter may be _", word_list.unknown_parts("_"), [])
    expect("a domain loop name passes", word_list.unknown_parts("pin_index"), [])
    expect("exact name", word_list.unknown_parts("do_GET"), [])
    expect("external prefix", word_list.unknown_parts("lv_obj_foo"), [])
    expect("a common English word passes (baseline)", word_list.unknown_parts("prepare_south_apex"), [])
    expect("a denylisted shortening is flagged", sorted(word_list.unknown_parts("temp_conn_repo")),
           ["conn", "repo", "temp"])
    expect("a single letter is flagged", word_list.unknown_parts("pin_q"), ["q"])
    expect("alphanumeric part numbers are one chunk",
           word_list.unknown_parts("board_io_create_gc9a01 chsc6x_read_data sht3x_read esp32c3_boot "
                                   "st7789_init ili9488_init xpt2046_read panel_4848s040_init".replace(" ", "_")), [])
    expect("a word with a digit tail is the word", word_list.unknown_parts("pass2_run"), [])
    expect("an unknown word with a digit tail is judged", word_list.unknown_parts("bfp2_run"), ["bfp2"])
    expect("a bare letter and digit is judged", word_list.unknown_parts("s3_run"), ["s3"])
    expect("an unknown word beside a letter-digit tail is judged", word_list.unknown_parts("xyz_a1"), ["xyz"])



def selftest_sources(word_list, expect):
    def names_of(findings):
        return sorted(name for _, name, *_ in findings)

    native = ("static int bfp_run(const char *src_name) {\n  int count = 0; /* int cfg_x; */\n"
              "  for (int i = 0; i < 3; i++) { x = foo_bar(ptr); }\n  return a * b;\n}\n"
              "#define BFP_MAX 3\n")
    expect("C declarations", declarations("a.c", native)[1],
           [(1, "bfp_run", "callable"), (1, "src_name", "local"), (2, "count", "local"),
            (3, "i", "local"), (6, "BFP_MAX", "callable")])
    expect("C verdicts", names_of(judge(word_list, "a.c", native)[0]), ["BFP_MAX", "bfp_run", "i"])
    expect("C: board_fingerprint passes",
           judge(word_list, "a.c", "int board_fingerprint_run(void);\n")[0], [])

    python = ("import board_fingerprint as bfp\ndef run(bfp_arg):\n    for i in range(3): pass\n"
              "    total_pins = 0  # namecheck: ok mirrors the wire key\n    cfg = 1\n")
    findings, excepted = judge(word_list, "a.py", python)
    expect("Python verdicts", names_of(findings), ["bfp", "bfp_arg", "cfg", "i"])
    expect("a vocabulary-clean name needs no exception", excepted, [])
    findings, excepted = judge(word_list, "a.py", "cfg = 1  # namecheck: ok dictated by the argparse dest\n")
    expect("exception with a reason", (findings, [item[1] for item in excepted]), ([], ["cfg"]))
    expect("exception without a reason fails",
           len(judge(word_list, "a.py", "cfg = 1  # namecheck: ok\n")[0]), 1)
    expect("only added lines are judged",
           judge(word_list, "a.py", "def board_fingerprint_run(): pass\n", {2})[0], [])

    loops = ("for (int pin_index = 0; pin_index < pin_count; pin_index++) {}\n")
    expect("C loop named for what it counts", judge(word_list, "a.c", loops)[0], [])
    loops = "for _ in range(3): pass\nfor pin in pins: pass\nfor index, pin in enumerate(pins): pass\n"
    expect("Python loops named or anonymous", judge(word_list, "a.py", loops)[0], [])
    expect("enumerate targets are judged", names_of(judge(word_list, "a.py", "for i, p in enumerate(q): pass\n")[0]),
           ["i", "p"])

    long_local = "def run():\n    one_two_three_four_five_six_seven = 1\n"
    expect("a 7-word local fails", [item[3] for item in judge(word_list, "a.py", long_local)[0]],
           [(7, 3, "local")])
    expect("a 3-word local passes", judge(word_list, "a.py", "def run():\n    pin_row_count = 1\n")[0], [])
    expect("a 5-word function passes", judge(word_list, "a.py", "def decay_capture_window_size_total(): pass\n")[0], [])
    expect("a 7-word function fails", [item[3] for item in judge(word_list, "a.py",
           "def decay_capture_window_size_total_count_seven(): pass\n")[0]], [(7, 6, "callable")])
    expect("a test sentence passes", judge(word_list, "test_a.py",
           "def test_a_pin_row_is_kept_when_the_count_is_zero(): pass\n")[0], [])
    expect("a long name can carry a counted exception", len(judge(word_list, "a.py",
           "def run():\n    one_two_three_four_five_six_seven = 1  # namecheck: ok mirrors the spec\n")[1]), 1)

    script = ("function bfpRun(boardId, cfg) {\n  const { fp, mac } = payload;\n"
              "  for (let i = 0; i < size; i++) {}\n  const done = (value) => value;\n}\n")
    expect("JS verdicts", names_of(judge(word_list, "a.js", script)[0]), ["bfpRun", "cfg", "fp", "i"])
    expect("string and comment content is not code",
           judge(word_list, "a.js", "// const bfp = 1\nconst text = 'let bfp';\n")[0], [])



def selftest_diagnostics(expect):
    def violation(number, name, unknown=("bfp",), too_long=None):
        return ("a.c", number, name, list(unknown), too_long, 5)

    found = diagnostics([violation(3, "bfp_x"), violation(9, "bfp_x"), violation(12, "bfp_x"),
                         violation(4, "bfp_y"), violation(5, "bfp_x", ("fp",))], [])
    expect("recurring name: once, first line, counted",
           [(line, message) for _, line, _, message in found if "`bfp_x` has `bfp`" in message],
           [(3, "`bfp_x` has `bfp`: write the whole word (also on 2 more lines)")])
    expect("a single declaration has no count", [text for _, _, _, text in found if "`bfp_y`" in text],
           ["`bfp_y` has `bfp`: write the whole word"])
    expect("other unknown parts stay separate", len(found), 3)
    long_one = (7, 3, "local")
    found = diagnostics([violation(1, "n", (), long_one), violation(2, "n", (), long_one)], [])
    expect("a long name is counted too", [(row, "also on 1 more line)" in message) for _, row, _, message in found], [(1, True)])


def scratch_git(scratch):
    """A function running git inside the scratch repository `scratch`."""
    def run_git(*arguments):
        return subprocess.run(["git", "-C", scratch, "-c", "user.name=t", "-c", "user.email=t@t",
                               *arguments], check=True, capture_output=True, text=True).stdout
    return run_git


def loader_source(statement):
    """Python source that loads this file as a module rooted at the cwd, then runs `statement`."""
    return ("import importlib.util, pathlib, sys; "
            f"spec = importlib.util.spec_from_file_location('namecheck', {str(Path(__file__).resolve())!r}); "
            "module = importlib.util.module_from_spec(spec); spec.loader.exec_module(module); "
            "module.ROOT = pathlib.Path('.').resolve(); " + statement)


def run_loader(loader, scratch, *arguments):
    """Run `loader` in the scratch repository, away from CI's real step summary."""
    environment = {key: value for key, value in os.environ.items() if key != "GITHUB_STEP_SUMMARY"}
    return subprocess.run([sys.executable, "-I", "-c", loader, *arguments], cwd=scratch,
                          capture_output=True, text=True, env=environment)


def selftest_moved(expect):
    with tempfile.TemporaryDirectory() as scratch:
        git_in_scratch = scratch_git(scratch)
        repository = Path(scratch)
        git_in_scratch("init", "-q", "-b", "main")
        (repository / "src.c").write_text("int bfp_moved(void);\nint bfp_edited(void);\nint bfp_twin(void);\n")
        (repository / "gone.c").write_text("int bfp_from_gone(void);\n")
        git_in_scratch("add", ".")
        git_in_scratch("commit", "-qm", "base")
        (repository / "src.c").write_text("")
        (repository / "gone.c").unlink()
        (repository / "dst.c").write_text("  int bfp_moved(void);\nint bfp_edited(int x);\nint bfp_twin(void);\n"
                                          "int bfp_twin(void);\nint bfp_from_gone(void);\n")
        git_in_scratch("add", "-A")
        git_in_scratch("commit", "-qm", "move")
        loader = loader_source("print(module.added_lines('HEAD~1'))")
        run = run_loader(loader, scratch)
        # line 1 moved (indent differs), 2 edited, 3 moved, 4 a second copy of one removed line, 5 moved from a deleted file
        expect("moved lines are not judged, edited and duplicated ones are",
               (run.returncode, run.stdout.strip()), (0, "{'dst.c': {2, 4}}"))


def selftest_shallow(expect):
    with tempfile.TemporaryDirectory() as scratch:
        git_in_scratch = scratch_git(scratch)
        origin = Path(scratch) / "origin"
        origin.mkdir()
        git_in_scratch("-C", str(origin), "init", "-q", "-b", "main")
        for message in ("base", "tip"):
            git_in_scratch("-C", str(origin), "commit", "-q", "--allow-empty", "-m", message)
        git_in_scratch("clone", "-q", "--depth", "1", f"file://{origin}", "clone")
        loader = loader_source("sys.exit(module.main(['check']))")
        run = run_loader(loader, Path(scratch) / "clone")
        expect("a depth-1 clone at main with no own commit grades nothing and passes",
               (run.returncode, "nothing to grade" in run.stderr), (0, True))


def selftest_diff(expect):
    with tempfile.TemporaryDirectory() as scratch:
        git_in_scratch = scratch_git(scratch)
        repository = Path(scratch)
        git_in_scratch("init", "-q", "-b", "main")
        (repository / "old.c").write_text("int bfp_old(void);\n")
        git_in_scratch("add", ".")
        git_in_scratch("commit", "-qm", "base")
        (repository / "old.c").write_text("int bfp_old(void);\nint board_fingerprint_new(void);\n")
        (repository / "bfp_core.c").write_text("int bfp_new(void);\n")
        git_in_scratch("add", ".")
        git_in_scratch("commit", "-qm", "change")
        loader = loader_source("module.ENFORCING = sys.argv[1] == 'enforce'; "
                               "sys.exit(module.main(['check', '--base', 'HEAD~1'] + sys.argv[2:]))")
        advisory = run_loader(loader, scratch, "advisory")
        expect("advisory: findings print, exit 0", (advisory.returncode, "advisory" in advisory.stdout), (0, True))
        run = run_loader(loader, scratch, "enforce")
        expect("enforcing: exit", run.returncode, 1)
        expect("end to end: old violation untouched", "old.c" in run.stdout, False)
        expect("end to end: new violation named", "bfp_core.c:1:5: `bfp_new`" in run.stdout, True)
        expect("end to end: new file name", "bfp_core.c:1:1: new file name" in run.stdout, True)

        def rdjson_run(mode, *extra):
            result = run_loader(loader, scratch, mode, "--format", "rdjson", *extra)
            expect(f"rdjson {mode} run could run", result.returncode in (0, 1), True)
            return result, json.loads(result.stdout)

        result, document = rdjson_run("advisory")
        first = next(item for item in document["diagnostics"] if "`bfp_new`" in item["message"])
        expect("rdjson advisory: severity, exit, text on stderr",
               (document["severity"], result.returncode, "bfp_core.c:1:5" in result.stderr), ("WARNING", 0, True))
        expect("rdjson: two diagnostics, the first located", (len(document["diagnostics"]), first["location"]),
               (2, {"path": "bfp_core.c", "range": {"start": {"line": 1, "column": 5}}}))
        expect("rdjson: message names the part", "`bfp`" in first["message"], True)
        expect("rdjson enforcing: ERROR", {item["severity"] for item in rdjson_run("enforce")[1]["diagnostics"]}, {"ERROR"})
        capped = rdjson_run("advisory", "--max-diagnostics", "1")[1]["diagnostics"]
        expect("rdjson cap: one finding and one pointer", (len(capped), "1 more" in capped[-1]["message"]), (2, True))


def command_selftest(_):
    word_list = WordList()
    failures = []

    def expect(label, got, want):
        if got != want:
            failures.append(f"{label}: got {got!r}, want {want!r}")

    selftest_names(word_list, expect)
    selftest_sources(word_list, expect)
    selftest_diagnostics(expect)
    selftest_moved(expect)
    selftest_shallow(expect)
    selftest_diff(expect)
    for failure in failures:
        print("namecheck selftest FAIL:", failure)
    print(f"namecheck selftest: {'FAILED' if failures else 'ok'}")
    return 1 if failures else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    subcommands = parser.add_subparsers(dest="command", required=True)
    check = subcommands.add_parser("check", help="names declared on lines this diff adds")
    check.add_argument("--base", help="compare against REF (default: merge base with origin/main)")
    check.add_argument("--format", choices=("text", "rdjson"), default="text",
                       help="rdjson: reviewdog Diagnostic Format on stdout, the text report on stderr")
    check.add_argument("--max-diagnostics", type=int, default=MAX_DIAGNOSTICS,
                       help="rdjson only: findings beyond this become one pointer to the step summary")
    report = subcommands.add_parser("report", help="count unknown parts over the whole tree; never fails")
    report.add_argument("--top", type=int, default=30)
    explain = subcommands.add_parser("explain", help="split NAME and show which parts are unknown")
    explain.add_argument("names", nargs="+")
    subcommands.add_parser("selftest", help="prove the check fires and stays quiet")
    arguments = parser.parse_args(argv)
    try:
        return {"check": command_check, "report": command_report, "explain": command_explain,
                "selftest": command_selftest}[arguments.command](arguments)
    except CannotRun as error:
        print(f"namecheck: cannot run: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
