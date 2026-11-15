#!/usr/bin/env python3
"""lvobjmark - every lv_obj call taken out of LumiLang stays findable by a marker in the code.

    python3 tools/lvobjmark.py check              every marker well formed and still true (rules 1-5)
    python3 tools/lvobjmark.py diff --base REF    REF...HEAD removes exactly the calls its markers add (rules 6-8)
    python3 tools/lvobjmark.py names              write tools/lv-obj-names.txt from the scope (at the cut only)
    python3 tools/lvobjmark.py selftest           break every rule in a scratch repository, show each caught

The marker is its own one-line span in C; in Python and shell `# ` and the same text, alone or trailing:

    /* @lv-obj-del <STEP> <function>[.arm][,...]: <lv_obj call>[*N] [...] -> <taker>|none */

STEP is a row of tools/lv-obj-deletions.tsv. A function named whole was deleted; `.arm` lost its object
arm. Calls carry no `(`, so the route's call-line count never sees a marker. The taker does the job now;
`none`: nothing took over, and the marker sits directly above or inside the `.arm` function.

check fails when (1) a marker is not that form, is `//`, longer than 160 characters, inside another
comment, outside the scope, or a `#` line beside another `#` line (commentcheck joins those into one
block); (2) its STEP is no ledger row; (3) a call is not in tools/lv-obj-names.txt; (4) a function named
whole is defined again in the scope, or an `.arm` function is gone; (5) the taker is not named on the
marker's line or in the next 3 code lines, or a `none` marker is not on an `.arm` function it names.
diff fails when (6) per call, the occurrences on the diff's removed lines minus those on its added code
lines differ from the counts of the markers it adds (a line edited or moved with its call removes none);
(7) a marked step's ledger row disagrees with the diff's calls or call lines (the route's
`lv_obj_[a-z_]+(` lines, base minus head), or a row changes with no marker of its step; (8) a marker the
diff removes does not come back with its STEP and calls.

Exit 0 clean, 1 a rule failed, 2 the question could not be asked. DEC-273. @req CI-48
"""
import argparse
import collections
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import commentcheck  # noqa: E402  measure() and compare(), run on the selftest's tree
import deepen  # noqa: E402
import loopscan  # noqa: E402  the engine's C reader: lex() and definitions()

ROOT = Path(__file__).resolve().parent.parent
SCOPE = ("lumilang/engine", "lumilang/render_harness", "tools/lumilangdump", "plugin/host/render", "plugin/host/os",
         "panel/test/lvglcmp", "lumilang/fuzz",
         "panel/main/panel_gesture.c", "panel/main/ui_settings.c", "panel/main/ctrl_channel.c",
         "panel/main/ui_clock.c", "panel/main/ui_lock.c", "panel/main/ui_wifi.c", "panel/main/panel_display.c",
         "panel/main/navbar.c")
NAMES = "tools/lv-obj-names.txt"
LEDGER = "tools/lv-obj-deletions.tsv"
HEADER = ["step", "branch", "commit", "call_lines", "calls"]
SLASH_SUFFIXES = (".c", ".h", ".inc")
HASH_SUFFIXES = (".py", ".sh")
LIMIT = 160
CODE_LINES = 3

FORM = "`/* @lv-obj-del STEP function[.arm],...: lv_obj_call[*N] ... -> taker|none */`"
BODY = (r"@lv-obj-del (?P<step>[A-Z]+[0-9]+[a-z]?) "
        r"(?P<functions>[A-Za-z_]\w*(?:\.arm)?(?:,[A-Za-z_]\w*(?:\.arm)?)*): "
        r"(?P<calls>lv_obj_[a-z0-9_]+(?:\*[1-9][0-9]*)?(?: lv_obj_[a-z0-9_]+(?:\*[1-9][0-9]*)?)*) "
        r"-> (?P<taker>[A-Za-z_][\w.]*)")
SLASH_MARKER = re.compile(r"^\s*(?P<comment>/\* " + BODY + r" \*/)\s*$")
HASH_MARKER = re.compile(r"^(?P<code>.*?)(?P<comment># " + BODY + r")\s*$")
TAG = re.compile(r"@lv-obj-del(?![\w-])")
TAG_PATTERN = "@lv-obj-del([^-[:alnum:]_]|$)"
NAME_PATTERN = r"lv_obj_[a-z0-9_]+\("                # rule 3's grep
CALL = re.compile(NAME_PATTERN)
CALL_LINE = re.compile(r"lv_obj_[a-z_]+\(")       # the route's call-line count (stepcount.py)
COMMENT = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|//[^\n]*|/\*.*?\*/', re.S)
PYTHON_DEFINITION = re.compile(r"^([ \t]*)(?:async[ \t]+)?def[ \t]+(\w+)[ \t]*\(", re.M)

Marker = collections.namedtuple("Marker", "path line step functions calls taker code")


class Unanswerable(Exception):
    """The question could not be asked: exit 2, never a pass."""


def git(root, *arguments, quiet_codes=()):
    """git's stdout in root; "" for an exit code in quiet_codes (grep's no match); Unanswerable otherwise."""
    done = subprocess.run(["git", "-C", str(root), *arguments], capture_output=True, text=True)
    if done.returncode in quiet_codes:
        return ""
    if done.returncode:
        raise Unanswerable("git %s: %s" % (arguments[0], done.stderr.strip() or "exit %d" % done.returncode))
    return done.stdout


def in_scope(path):
    return any(path == entry or path.startswith(entry + "/") for entry in SCOPE)


def uses_slash_comments(path):
    return path.endswith(SLASH_SUFFIXES)


def to_marker(path, number, found):
    calls = collections.Counter()
    for item in found["calls"].split():
        name, _, count = item.partition("*")
        calls[name] += int(count or 1)
    functions = tuple((name.removesuffix(".arm"), name.endswith(".arm")) for name in found["functions"].split(","))
    code = found.groupdict().get("code") or ""
    return Marker(path, number, found["step"], functions, calls, found["taker"], code)


def match_marker(path, text):
    return (SLASH_MARKER if uses_slash_comments(path) else HASH_MARKER).match(text)


def parse(path, number, text):
    """The marker on this line, or None when it is not the one-line form of this file's language."""
    found = match_marker(path, text)
    return to_marker(path, number, found) if found else None


def comment_spans(text):
    """(first line, last line, text) of every C comment, strings skipped."""
    spans, line, position = [], 1, 0
    for found in COMMENT.finditer(text):
        token = found.group()
        if token[0] != "/":
            continue
        line += text.count("\n", position, found.start())
        position = found.start()
        spans.append((line, line + token.count("\n"), token))
    return spans


def placement_problem(path, lines, number, spans, found):
    """Rule 1's placement: a C marker is its own span, a `#` marker alone beside no other `#` line."""
    if uses_slash_comments(path):
        span = next((span for span in spans if span[0] <= number <= span[1]), None)
        if span is None or span[0] != span[1] or span[2] != found["comment"]:
            return "inside another comment: a marker is a /* */ span of its own"
        return None
    if found["code"].strip():
        return None
    for neighbour in (number - 2, number):
        if 0 <= neighbour < len(lines) and lines[neighbour].lstrip().startswith("#"):
            return "beside another # line, which commentcheck joins into one block: leave a blank or code line"
    return None


def read_marker(path, lines, number, spans):
    """(marker, None) for a well placed marker on line `number`, else (None, rule 1's complaint)."""
    text = lines[number - 1]
    if not in_scope(path):
        return None, "outside the scope, where no rule reads it (SCOPE in tools/lvobjmark.py)"
    if not path.endswith(SLASH_SUFFIXES + HASH_SUFFIXES):
        return None, "a marker lives in C, Python or shell"
    found = match_marker(path, text)
    if not found:
        written = "the // form" if "//" in TAG.split(text)[0] else "not the one-line form"
        return None, "%s; write %s" % (written, FORM)
    if len(found["comment"]) > LIMIT:
        return None, "longer than %d characters: split it into spans of the same step and function" % LIMIT
    problem = placement_problem(path, lines, number, spans, found)
    return (None, problem) if problem else (to_marker(path, number, found), None)


def read_names(root):
    path = Path(root, NAMES)
    if not path.exists():
        raise Unanswerable("%s is missing: `lvobjmark.py names` writes it at the cut" % NAMES)
    return set(path.read_text().split())


def read_ledger(text):
    """({step: (call lines, calls)}, [rule 2 complaints]) of the ledger's text."""
    rows, problems = {}, []
    lines = text.rstrip("\n").split("\n")
    if lines[0].split("\t") != HEADER:
        problems.append("rule 2: %s: the header is not %s" % (LEDGER, "\\t".join(HEADER)))
    for number, line in enumerate(lines[1:], 2):
        cells = line.split("\t")
        if len(cells) != len(HEADER) or not all(re.fullmatch(r"-?\d+", cell) for cell in cells[3:]):
            problems.append("rule 2: %s:%d: not five tab-separated cells ending in two counts" % (LEDGER, number))
        elif cells[0] in rows:
            problems.append("rule 2: %s:%d: step %s has a row already" % (LEDGER, number, cells[0]))
        else:
            rows[cells[0]] = (int(cells[3]), int(cells[4]))
    return rows, problems


def ledger_file(root):
    path = Path(root, LEDGER)
    if not path.exists():
        raise Unanswerable("%s is missing" % LEDGER)
    return read_ledger(path.read_text())


def tagged_lines(root):
    """{path: [line numbers]} of every tracked code line carrying the tag, this tool excepted."""
    found = collections.defaultdict(list)
    listing = git(root, "grep", "-n", "-I", "-E", TAG_PATTERN, "--", *("*" + suffix for suffix in SLASH_SUFFIXES
                  + HASH_SUFFIXES), ":!tools/lvobjmark.py", quiet_codes=(1,))
    for row in listing.splitlines():
        path, number, _ = row.split(":", 2)
        found[path].append(int(number))
    return found


def collect(root, names, steps):
    """(markers, problems, {path: (lines, spans)}) over the tree: rules 1-3."""
    markers, problems, files = [], [], {}
    for path, numbers in sorted(tagged_lines(root).items()):
        text = Path(root, path).read_text(errors="replace")
        lines, spans = files[path] = (text.split("\n"), comment_spans(text) if uses_slash_comments(path) else [])
        for number in numbers:
            marker, problem = read_marker(path, lines, number, spans)
            if problem:
                problems.append("rule 1: %s:%d: %s" % (path, number, problem))
                continue
            markers.append(marker)
            where = "%s:%d" % (path, number)
            if marker.step not in steps:
                problems.append("rule 2: %s: step %s is no row of %s" % (where, marker.step, LEDGER))
            problems += ["rule 3: %s: %s is not in %s, the scope's lv_obj calls at the cut" % (where, call, NAMES)
                         for call in sorted(marker.calls) if call not in names]
    return markers, problems, files


def file_definitions(path, text):
    """(name, first line, last line) of every function the file defines: C by loopscan's reader, Python by def."""
    if uses_slash_comments(path):
        tokens, _ = loopscan.lex(text)
        return [(name, tokens[start][2], tokens[close][2]) for name, start, _, close in loopscan.definitions(tokens)]
    lines, out = text.split("\n"), []
    for found in PYTHON_DEFINITION.finditer(text):
        first = text.count("\n", 0, found.start()) + 1
        last = first
        for number in range(first + 1, len(lines) + 1):
            body = lines[number - 1]
            if body.strip() and len(body) - len(body.lstrip()) <= len(found[1]):
                break
            last = number if body.strip() else last
        out.append((found[2], first, last))
    return out


def definitions(root, names):
    """{name: [(path, first line, last line)]} of the scope's definitions of these function names."""
    found = collections.defaultdict(list)
    if not names:
        return found
    listing = git(root, "grep", "-l", "-w", "-E", "|".join(sorted(names)), "--", *SCOPE, quiet_codes=(1,))
    for path in listing.split():
        if uses_slash_comments(path) or path.endswith(".py"):
            for name, first, last in file_definitions(path, Path(root, path).read_text(errors="replace")):
                if name in names:
                    found[name].append((path, first, last))
    return found


def code_lines(path, lines, number):
    """(line number, text) of the next CODE_LINES lines after line `number` that are neither blank nor comment."""
    comment = ("/*", "*", "//") if uses_slash_comments(path) else ("#",)
    out = []
    for line in range(number + 1, len(lines) + 1):
        text = lines[line - 1].strip()
        if text and not text.startswith(comment):
            out.append((line, text))
            if len(out) == CODE_LINES:
                break
    return out


def mentions(word, texts):
    pattern = re.compile(r"(?<![\w.])" + re.escape(word) + r"(?!\w)")
    return any(pattern.search(text) for text in texts)


def definition_problems(marker, where, defined):
    """Rule 4: a function named whole is defined nowhere in the scope, an `.arm` function somewhere."""
    problems = []
    for name, arm in marker.functions:
        places = defined.get(name, [])
        if not arm and places:
            problems.append("rule 4: %s: %s, named deleted whole, is defined again at %s:%d" % (where, name, *places[0][:2]))
        if arm and not places:
            problems.append("rule 4: %s: %s.arm names a function the scope no longer defines" % (where, name))
    return problems


def attachment_problems(marker, where, lines, defined):
    """Rule 5: the taker is named near the marker; a `none` marker is on an `.arm` function it names."""
    after = code_lines(marker.path, lines, marker.line)
    if marker.taker != "none":
        if mentions(marker.taker, [marker.code] + [text for _, text in after]):
            return []
        return ["rule 5: %s: the taker %s is not named on this line or in the next %d code lines"
                % (where, marker.taker, CODE_LINES)]
    following = {line for line, _ in after}
    if any(path == marker.path and (first <= marker.line <= last or first in following)
           for name, arm in marker.functions if arm for path, first, last in defined.get(name, [])):
        return []
    return ["rule 5: %s: a none marker sits directly above or inside an .arm function it names" % where]


def check(root):
    """(markers, problems) of rules 1-5 over the tree."""
    names = read_names(root)
    steps, problems = ledger_file(root)
    markers, found, files = collect(root, names, steps)
    problems += found
    defined = definitions(root, {name for marker in markers for name, _ in marker.functions})
    for marker in markers:
        where = "%s:%d" % (marker.path, marker.line)
        problems += definition_problems(marker, where, defined)
        problems += attachment_problems(marker, where, files[marker.path][0], defined)
    return markers, problems


def changed_lines(root, base):
    """{path: ([removed], [added])} of base...HEAD over the scope."""
    if not deepen.deepen("merge-base", base, "HEAD", root=root):
        raise Unanswerable("the clone is shallow and the history to %s could not be fetched" % base)
    if not git(root, "rev-parse", "--verify", "--quiet", base + "^{commit}", quiet_codes=(1,)):
        raise Unanswerable("%s is not a commit here" % base)
    text = git(root, "diff", "--unified=0", "--no-color", "--no-ext-diff", "--src-prefix=a/", "--dst-prefix=b/",
               base + "...HEAD", "--", *SCOPE)
    changes, path, body = {}, None, False
    for line in text.split("\n"):
        if line.startswith("diff --git "):
            path, body = None, False
        elif not body and line.startswith(("--- a/", "+++ b/")):
            path = line[6:]
        elif line.startswith("@@"):
            body = True
        elif body and line[:1] in ("-", "+") and path:
            changes.setdefault(path, ([], []))[line[0] == "+"].append(line[1:])
    return changes


def marker_calls(changes, side):
    """Counter of (step, call) over the markers on one side (0 removed, 1 added) of the diff."""
    counts = collections.Counter()
    for path, sides in changes.items():
        for text in sides[side]:
            marker = parse(path, 0, text) if TAG.search(text) else None
            for call, count in (marker.calls.items() if marker else ()):
                counts[(marker.step, call)] += count
    return counts


def held_calls(lines):
    return collections.Counter(call[:-1] for text in lines for call in CALL.findall(text))


def removed_calls(changes):
    """(Counter of calls the removed lines hold beyond the added code lines, call lines base minus head)."""
    removed = [text for sides in changes.values() for text in sides[0]]
    added = [text for sides in changes.values() for text in sides[1]]
    call_lines = sum(1 for text in removed if CALL_LINE.search(text))
    call_lines -= sum(1 for text in added if CALL_LINE.search(text))
    # a marker miswritten with `(` must not cancel the call it names
    return held_calls(removed) - held_calls(text for text in added if not TAG.search(text)), call_lines


def ledger_at(root, revision):
    text = git(root, "show", "%s:%s" % (revision, LEDGER), quiet_codes=(128,))
    if not text and revision == "HEAD":
        raise Unanswerable("HEAD holds no %s" % LEDGER)
    return read_ledger(text)[0] if text else {}


def ledger_problems(root, base, step_calls, call_lines):
    """Rule 7: the ledger rows of the steps the diff marks hold its calls and call lines; no other row moves."""
    head, before, problems = ledger_at(root, "HEAD"), ledger_at(root, base), []
    for step, calls in sorted(step_calls.items()):
        if step not in head:
            problems.append("rule 7: the diff marks step %s and %s has no row for it" % (step, LEDGER))
        elif head[step][1] != calls:
            problems.append("rule 7: %s's row says %d calls, its added markers %d" % (step, head[step][1], calls))
    if step_calls and sum(head.get(step, (0, 0))[0] for step in step_calls) != call_lines:
        problems.append("rule 7: the rows of %s say %d call lines, the diff removes %d"
                        % (",".join(sorted(step_calls)), sum(head.get(step, (0, 0))[0] for step in step_calls), call_lines))
    problems += ["rule 7: %s's row is gone from %s" % (step, LEDGER) for step in sorted(set(before) - set(head))]
    problems += ["rule 7: %s's row changed and the diff adds no marker of that step" % step
                 for step in sorted(head) if head[step] != before.get(step) and step not in step_calls]
    return problems


def diff(root, base):
    """Rules 6-8 over base...HEAD: (calls removed, problems)."""
    changes = changed_lines(root, base)
    added, removed = marker_calls(changes, 1), marker_calls(changes, 0)
    problems = ["rule 8: a marker of %s naming %s went (%d calls) and came back with %d"
                % (step, call, count, added[(step, call)]) for (step, call), count in sorted(removed.items())
                if added[(step, call)] < count]
    new = added - removed
    named, step_calls = collections.Counter(), collections.Counter()
    for (step, call), count in new.items():
        named[call] += count
        step_calls[step] += count
    calls, call_lines = removed_calls(changes)
    problems += ["rule 6: %s: the diff removes %d, its added markers name %d" % (call, calls[call], named[call])
                 for call in sorted(set(calls) | set(named)) if calls[call] != named[call]]
    return calls, problems + ledger_problems(root, base, step_calls, call_lines)


def write_names(root):
    listing = git(root, "grep", "-ohE", NAME_PATTERN, "--", *SCOPE, quiet_codes=(1,))
    names = sorted({name.rstrip("(") for name in listing.split()})
    Path(root, NAMES).write_text("".join(name + "\n" for name in names))
    return names


# --------------------------------------------------------------- selftest --

GOOD_PART = """\
/* Draws a knob. */
static int knob_at(int value)
{
    /* @lv-obj-del D1 knob_at.arm: lv_obj_get_width -> none */
    return value * 2;
}

/* @lv-obj-del D1 knob_hide: lv_obj_add_flag lv_obj_set_style_bg_opa*2 -> knob_record_hide */
static void knob_record_hide(int record)
{
    (void)record;
}
"""
BASE_PART = """\
/* Draws a knob. */
static int knob_at(int value)
{
#if LUMILANG_RECORDS
    return value * 2;
#else
    return lv_obj_get_width(knob) + value;
#endif
}

static void knob_hide(void *knob)
{
    lv_obj_add_flag(knob, 1);
    lv_obj_set_style_bg_opa(knob, 0, 0);
    lv_obj_set_style_bg_opa(knob, 0, 1);
}

static void knob_record_hide(int record)
{
    (void)record;
}
"""
PART = "lumilang/engine/lumilang_knob.inc"
SCRIPT = "lumilang/render_harness/build.py"
LEDGER_EMPTY = "\t".join(HEADER) + "\n"
LEDGER_GOOD = LEDGER_EMPTY + "D1\tlv-obj-del-d1-dead-arms\t-\t4\t4\n"
HIDE = "/* @lv-obj-del D1 knob_hide: lv_obj_add_flag lv_obj_set_style_bg_opa*2 -> knob_record_hide */"
ARM = "    /* @lv-obj-del D1 knob_at.arm: lv_obj_get_width -> none */"
LONG = "# " + " ".join(["the object arm is gone and this comment says why at some length"] * 4)
PYTHON_MARKER = "# @lv-obj-del D1 knob_hide: lv_obj_del -> arm_records"
PYTHON_FUNCTION = "def arm_records(flags):\n    %s\n"
KNOB_AT, KNOB_HIDE, KNOB_RECORD = BASE_PART.split("\n\n")
GOOD_AT, GOOD_RECORD = GOOD_PART.split("\n\n")
EDITED_PART = (BASE_PART.replace("{\n#if", "{\n    int width = lv_obj_get_width(knob);\n#if")
               .replace("lv_obj_get_width(knob) + value", "width + value").replace("knob, 1)", "knob, NULL)"))

# (case, file, its text on the good tree, the rule check must report or 0 for none,
#  commentcheck's verdict on the same tree: None not asked, True it fails, False it passes)
CHECK_CASES = [
    ("the good tree", PART, GOOD_PART, 0, False),
    ("N1 a marker written as a line of a 3-line comment", PART,
     GOOD_PART.replace(HIDE, "/* Hides a knob.\n * " + HIDE[3:-3] + "\n */"), 1, False),
    ("a marker span inside an open comment", PART, GOOD_PART.replace(HIDE, "/* Hides a knob,\n" + HIDE + "\n */"), 1, None),
    ("N2 parentheses and x2 in the call list", PART,
     GOOD_PART.replace("lv_obj_set_style_bg_opa*2", "lv_obj_set_style_bg_opa() x2"), 1, None),
    ("N3 a function named whole is still defined", PART, GOOD_PART.replace("D1 knob_hide:", "D1 knob_record_hide:"), 4, None),
    ("N5 a call the scope never made", PART, GOOD_PART.replace("lv_obj_add_flag", "lv_obj_add_flags"), 3, None),
    ("N7 the // form", PART, GOOD_PART.replace(HIDE, "// " + HIDE[3:-3]), 1, None),
    ("a step with no ledger row", PART, GOOD_PART.replace("D1 knob_hide", "D9 knob_hide"), 2, None),
    ("an .arm function the scope no longer defines", PART, GOOD_PART.replace("knob_at(", "knob_value("), 4, None),
    ("comments between a marker and its taker are no code lines", PART,
     GOOD_PART.replace(HIDE, HIDE + "\n/* One. */\n/* Two. */\n/* Three. */"), 0, None),
    ("a taker more than 3 code lines away", PART,
     GOOD_PART.replace(HIDE, HIDE + "\nstatic int one;\nstatic int two;\nstatic int three;"), 5, None),
    ("a none marker off its .arm function", PART, GOOD_PART.replace(ARM + "\n", "") + ARM.strip() + "\nstatic int x;\n", 5, None),
    ("a marker over 160 characters", PART, GOOD_PART.replace("lv_obj_add_flag ", "lv_obj_add_flag " * 9), 1, None),
    ("a marker after code on its line", PART, GOOD_PART.replace(ARM, "    (void)value; " + ARM.strip()), 1, None),
    ("a marker outside the scope", "panel/main/elsewhere.c", GOOD_PART, 1, None),
    ("Python: a marker standing alone", SCRIPT,
     PYTHON_FUNCTION % "# Records only.\n    flags = list(flags)\n\n    %s\n    return arm_records(flags)" % PYTHON_MARKER, 0, False),
    ("Python: a trailing marker", SCRIPT, PYTHON_FUNCTION % ("return arm_records(flags)  " + PYTHON_MARKER), 0, False),
    ("Python: a marker as the last line of a long comment group", SCRIPT,
     PYTHON_FUNCTION % "\n    ".join([LONG, LONG, PYTHON_MARKER, "return flags"]), 1, True),
    ("Python: two markers side by side", SCRIPT, PYTHON_FUNCTION % "\n    ".join([PYTHON_MARKER, PYTHON_MARKER, "return flags"]), 1, False),
]
# (case, the commit it starts from, files written over the good step's, the rule diff must report or 0)
DIFF_CASES = [
    ("the good step", "base", {}, 0),
    ("N4 a removed call no marker names", "base", {PART: GOOD_PART.replace(HIDE + "\n", "")}, 6),
    ("the ledger row miscounts the calls", "base", {LEDGER: LEDGER_GOOD.replace("4\n", "3\n")}, 7),
    ("the ledger row miscounts the call lines", "base", {LEDGER: LEDGER_GOOD.replace("\t4\t", "\t5\t")}, 7),
    ("call lines moved verbatim to another file need no marker", "base",
     {PART: KNOB_AT + "\n\n" + KNOB_RECORD, "lumilang/engine/lumilang_knob_hide.inc": KNOB_HIDE + "\n",
      LEDGER: LEDGER_EMPTY}, 0),
    ("an edited line that keeps its call removes none: a call hoisted to a local, an argument changed", "base",
     {PART: EDITED_PART, LEDGER: LEDGER_EMPTY}, 0),
    ("a deleted call needs its marker beside an edited line keeping the same call", "base",
     {PART: BASE_PART.replace("    lv_obj_set_style_bg_opa(knob, 0, 0);\n", "").replace("knob, 0, 1)", "knob, 255, 1)"),
      LEDGER: LEDGER_EMPTY}, 6),
    ("a marker miswritten with ( cancels no removed call", "base",
     {PART: BASE_PART.replace("lv_obj_add_flag(knob, 1);", "/* @lv-obj-del D1 knob_hide: lv_obj_add_flag() -> none */"),
      LEDGER: LEDGER_EMPTY}, 6),
    ("N6 a later commit drops a marker", "step", {PART: GOOD_PART.replace(ARM + "\n", "")}, 8),
    ("a marker moved with its code", "step", {PART: GOOD_RECORD + "\n" + GOOD_AT + "\n"}, 0),
]


def scratch(root, files, message):
    for path, text in files.items():
        Path(root, path).parent.mkdir(parents=True, exist_ok=True)
        Path(root, path).write_text(text)
    git(root, "add", "-A")
    if message:
        git(root, "-c", "user.name=t", "-c", "user.email=t@t", "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null",
            "commit", "-q", "-m", message)


def build_fixture(root):
    """{"base": sha, "step": sha}: a part with object arms, then the good step that deletes them."""
    git(root, "init", "-q")
    scratch(root, {NAMES: "lv_obj_add_flag\nlv_obj_del\nlv_obj_get_width\nlv_obj_set_style_bg_opa\n",
                   LEDGER: LEDGER_EMPTY, PART: BASE_PART, SCRIPT: PYTHON_FUNCTION % "return flags"}, "base")
    base = git(root, "rev-parse", "HEAD").strip()
    scratch(root, {PART: GOOD_PART, LEDGER: LEDGER_GOOD}, "step")
    return {"base": base, "step": git(root, "rev-parse", "HEAD").strip()}


def reports(problems, rule):
    return any(problem.startswith("rule %d:" % rule) for problem in problems) if rule else not problems


def run_cases(root, commits):
    """(case, caught, problems) for every case of both tables."""
    results = []
    for name, path, text, rule, comments_fail in CHECK_CASES:
        git(root, "reset", "-q", "--hard", commits["step"])
        scratch(root, {path: text}, None)
        problems = check(root)[1]
        results.append(("check: " + name, reports(problems, rule), problems))
        if comments_fail is not None:
            entered = commentcheck.compare(commentcheck.measure(root), {})[1]
            results.append(("  commentcheck %s it" % ("fails" if comments_fail else "passes"),
                            bool(entered) == comments_fail, entered))
    for name, start, files, rule in DIFF_CASES:
        git(root, "reset", "-q", "--hard", commits[start])
        scratch(root, {**({PART: GOOD_PART, LEDGER: LEDGER_GOOD} if start == "base" else {}), **files}, name)
        problems = diff(root, commits[start])[1]
        results.append(("diff: " + name, reports(problems, rule), problems))
    return results


def selftest(_args):
    with tempfile.TemporaryDirectory(prefix="lvobjmark-") as directory:
        root = Path(directory)
        results = run_cases(root, build_fixture(root))
    results.append(("the route's call-line count sees N2's list and never a marker",
                    bool(CALL_LINE.search("lv_obj_set_style_bg_opa() x2")) and not CALL_LINE.search(GOOD_PART), []))
    for name, caught, problems in results:
        print("  %s  %s" % ("ok  " if caught else "FAIL", name) + ("" if caught else ": " + ("; ".join(problems) or "none")))
    failed = sum(1 for _, caught, _ in results if not caught)
    print("lvobjmark selftest: %s" % ("%d of %d failed" % (failed, len(results)) if failed else "ok, %d cases" % len(results)))
    return 1 if failed else 0


def report(problems, clean):
    for problem in problems:
        print("FAIL " + problem)
    print(clean if not problems else "lvobjmark: %d problems" % len(problems))
    return 1 if problems else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check", help="every marker well formed and still true (rules 1-5)")
    against = commands.add_parser("diff", help="REF...HEAD removes exactly the calls its markers add (rules 6-8)")
    against.add_argument("--base", required=True, help="the commit the step started from")
    commands.add_parser("names", help="write %s from the scope, at the deletion branch's cut only" % NAMES)
    commands.add_parser("selftest", help="break every rule in a scratch repository and show each caught")
    args = parser.parse_args(argv)
    try:
        if args.command == "selftest":
            return selftest(args)
        if args.command == "names":
            print("wrote %s: %d names" % (NAMES, len(write_names(ROOT))))
            return 0
        if args.command == "diff":
            calls, problems = diff(ROOT, args.base)
            return report(problems, "lvobjmark diff: %d calls removed, every one marked" % sum(calls.values()))
        markers, problems = check(ROOT)
        return report(problems, "lvobjmark check: %d markers, all well formed and true" % len(markers))
    except Unanswerable as error:
        print("lvobjmark: cannot ask: %s" % error)
        return 2


if __name__ == "__main__":
    sys.exit(main())
