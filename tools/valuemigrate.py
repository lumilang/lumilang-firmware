#!/usr/bin/env python3
"""valuemigrate - rewrite a LumiLang document's old value forms as value strings (FMT-29, V5.1), host-side only.

    valuemigrate.py check [--repo] [FILE...]
                                           name each old read form left, file and line; exit 1 when there is one.
                                           --repo: every checked-in document, C, Markdown and Python file (CI)
    valuemigrate.py rewrite FILE...        rewrite JSON documents in place, keeping every byte around a rewritten value
    valuemigrate.py prove FILE... --harness-old BIN [--harness BIN] [--size WxH]
                                           render each document with main's reader (old text) and this tree's (the
                                           rewrite): pixels and layout must match
    valuemigrate.py - < doc.json           print the rewrite of one document

A value is text outside braces and an expression inside: `{"$": k}` is `"{k}"`, `{"expr": e}` is `"{e}"`, a compare is
`"{k == 0}"`, a pick `"{k > 1 ? 'lit' : 'dim'}"`, a text list one template (`"Temp {fixed(temp, 1)} °C"`, `step` as
fixed(), `digits` as pad()), a `while` entry's condition its `state` (`"{open == 1}"`), a parameter in a pick its name.
What stays as written is what the panel's parser keeps, its VALUE_REFERENCES table read from lumilang/engine/luminode.c:
a plain `$` under a key a control writes back (a `binding`'s entries), and a `$` or `expr` carrying `min`, `max` or
`ease`; never a compare or a pick. Anything else old is refused by the panel and named here (exit 1).
`rewrite` and `prove` are the one-time migration; `check` stays.
@req FMT-29
"""
import argparse
import ast
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lumilangvalues import step_decimals  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


def engine_references():
    """The parser's VALUE_REFERENCES (lumilang/engine/luminode.c) as key names: the one list, read where it lives."""
    table = re.search(r"VALUE_REFERENCES\[\] = \{([^}]*)\}", (ROOT / "lumilang/engine/luminode.c").read_text()).group(1)
    names = dict(re.findall(r'(LUMIK_\w+)\s*=\s*\d+,\s*/\* "([^"]+)" \*/', (ROOT / "lumilang/engine/generated/lumilang_ids.h").read_text()))
    return {names[name.strip()] for name in table.split(",") if name.strip()}


FORMS = ("$", "expr")
REFERENCES = engine_references()   # under these a plain `$` stays: a control writes it back
COMPARE = {"eq": "==", "ne": "!=", "gt": ">", "lt": "<", "ge": ">=", "le": "<="}
NEVER = set(COMPARE) | {"then", "else"}   # a compare or a pick is never kept
FORMAT = {"step", "digits"}
KEPT_OPTIONS = {"min", "max", "ease"}
NAME = re.compile(r"[A-Za-z_./][A-Za-z0-9_.]*")
NAME_MAX = 15   # a state key: the checker's contract and the keys the panel writes hold 15 bytes
TEMPLATE_PARTS = 8


class Unmapped(Exception):
    """An old form with no value form; it stays as written."""


def is_old(value):
    return isinstance(value, dict) and ("$" in value or "expr" in value)


def kept(old, key, parent):
    """Whether the parser keeps old form `old` under `key` (its object under `parent`), as luminode.c's on_end() does."""
    if set(old) & NEVER:
        return False
    return bool(set(old) & KEPT_OPTIONS) or ("expr" not in old and (key in REFERENCES or parent == "binding"))


def quoted(text):
    """A text as a quoted template inside an expression."""
    return "'" + text.replace("\\", "\\\\").replace("'", "\\'").replace("{", "\\{") + "'"


def literal(value):
    """A compare's or a pick's operand as an expression."""
    if isinstance(value, bool):
        return "1" if value else "0"
    if isinstance(value, (int, float)):
        text = repr(value)
        return text[:-2] if text.endswith(".0") else text
    if isinstance(value, str):
        return quoted(value)
    if is_pick(value):
        return "(" + pick_text(value) + ")"
    if isinstance(value, dict) and list(value) == ["param"] and isinstance(value["param"], str):
        return value["param"]   # a parameter is a name
    raise Unmapped("an operand that is no number, text or pick: %r" % (value,))


def source_text(old):
    """The expression an old form reads: its key, or its expression (`tick` is g.uptime)."""
    form = "$" if "$" in old else "expr"
    source = old[form]
    if not isinstance(source, str) or not source.strip():
        raise Unmapped("an empty or non-text %s" % form)
    if form == "$":
        if not NAME.fullmatch(source) or len(source) > NAME_MAX or source in ("i", "total"):
            raise Unmapped("a $ key a value cannot name: %r" % source)
        return source, True
    if "{" in source or "'" in source:
        raise Unmapped("an expression holding a brace or a quote: %r" % source)
    return re.sub(r"(?<![\w.])tick(?![\w.(])", "g.uptime", source), False


def condition_text(old):
    """An old form with its compare, as one expression."""
    source, simple = source_text(old)
    compares = [key for key in COMPARE if key in old]
    if len(compares) > 1:
        raise Unmapped("two compares in one form")
    if not compares:
        return source, simple
    left = source if simple else "(" + source + ")"
    return "%s %s %s" % (left, COMPARE[compares[0]], literal(old[compares[0]])), False


def formatted(old, text, simple):
    """`step` as fixed(), `digits` as pad()."""
    decimals = step_decimals(old["step"]) if "step" in old else None
    if decimals is not None:
        text, simple = "fixed(%s, %d)" % (text, decimals), True
    if isinstance(old.get("digits"), int) and old["digits"] > 0:
        text, simple = "pad(%s, %d)" % (text, old["digits"]), True
    return text, simple


def is_pick(value):
    return is_old(value) and ("then" in value or "else" in value)


def pick_text(old):
    condition, _ = condition_text(old)
    return "%s ? %s : %s" % (condition, literal(old.get("then", "")), literal(old.get("else", "")))


def value_text(old):
    """The expression one old form is, inside braces."""
    unknown = set(old) - set(FORMS) - set(COMPARE) - FORMAT - {"then", "else"}
    if unknown:
        raise Unmapped("options a value has no form for: %s" % ", ".join(sorted(unknown)))
    if is_pick(old):
        return pick_text(old)
    text, simple = condition_text(old)
    return formatted(old, text, simple)[0]


def escaped(text):
    """A literal run of a template: a backslash and a brace as letters."""
    return text.replace("\\", "\\\\").replace("{", "\\{")


def template_of(parts):
    """A text list as one template string."""
    if not 1 <= len(parts) <= TEMPLATE_PARTS:
        raise Unmapped("a text list of %d parts" % len(parts))
    out = ""
    for part in parts:
        if isinstance(part, str):
            out += escaped(part)
        elif is_old(part):
            out += "{" + value_text({key: part[key] for key in part if key not in KEPT_OPTIONS}) + "}"
        else:
            raise Unmapped("a text list part that is no text and no value")
    return out


def while_entry(entry):
    """A `while` entry whose condition is a `$` or an `expr`: the condition moves into `state`."""
    condition = {key: entry[key] for key in entry if key in FORMS or key in COMPARE}
    rest = {key: migrate(entry[key], key) for key in entry if key not in condition}
    return {"state": "{" + condition_text(condition)[0] + "}", **rest}


def migrate(value, key=None, notes=None, parent=None):
    """`value` under `key` with every old read form rewritten; what stays is listed in `notes`."""
    notes = [] if notes is None else notes
    if isinstance(value, list):
        if key == "text" and any(is_old(part) for part in value):
            try:
                return template_of(value)
            except Unmapped as why:
                notes.append("text: %s" % why)
                return value
        if key == "while":
            return [migrate_while(item, notes) for item in value]
        return [migrate(item, key, notes) for item in value]
    if not isinstance(value, dict):
        return value
    if is_old(value):
        return migrate_old(value, key, notes, parent)
    return {name: migrate(member, name, notes, key) for name, member in value.items()}


def migrate_while(entry, notes):
    if isinstance(entry, dict) and ("$" in entry or "expr" in entry) and "state" not in entry:
        try:
            return while_entry(entry)
        except Unmapped as why:
            notes.append("while: %s" % why)
            return entry
    return migrate(entry, "while", notes)


def migrate_old(old, key, notes, parent=None):
    if kept(old, key, parent):
        return {name: (member if name in FORMS else migrate(member, name, notes)) for name, member in old.items()}
    try:
        return "{" + value_text(old) + "}"
    except Unmapped as why:
        notes.append("%s: %s" % (key, why))
        return old


def old_forms(value, key=None, parent=None, found=None, at=0):
    """(offset, key) of each old read form the parser refuses; `value` a Spans node, its members' offsets kept."""
    found = [] if found is None else found
    plain, start, _, children, _ = value
    if isinstance(plain, dict):
        if is_old(plain) and not kept(plain, key, parent):
            found.append((at + start, key))
        for name, member in (children or {}).items():
            old_forms(member, name, key, found, at)
    elif isinstance(plain, list):
        for item in (children or {}).values():
            old_forms(item, key, None, found, at)
    return found


# ------------------------------------------------------------- span-keeping JSON rewrite

class Spans:
    """A JSON text parsed with each value's (start, end) offsets, so a rewrite touches only the bytes it changes."""

    WHITESPACE = " \t\r\n"

    def __init__(self, text):
        self.text = text

    @staticmethod
    def padded(node):
        return node[3] is not None and node[4][node[1] + 1:node[1] + 2] == " "

    def skip(self, at):
        while at < len(self.text) and self.text[at] in self.WHITESPACE:
            at += 1
        return at

    def parse(self, at=0):
        """(value, start, end, children, text): children maps a member name or index to its own tuple."""
        at = self.skip(at)
        letter = self.text[at]
        if letter in "{[":
            return self.container(at, "}" if letter == "{" else "]")
        value, end = json.JSONDecoder().raw_decode(self.text, at)
        return value, at, end, None, self.text

    def container(self, start, close):
        at, children, value = self.skip(start + 1), {}, {} if close == "}" else []
        index = 0
        while self.text[at] != close:
            if close == "}":
                name, at = json.JSONDecoder().raw_decode(self.text, at)
                at = self.skip(self.skip(at) + 1)
            child = self.parse(at)
            if close == "}":
                value[name] = child[0]
                children[name] = child
            else:
                value.append(child[0])
                children[index] = child
                index += 1
            at = self.skip(child[2])
            if self.text[at] == ",":
                at = self.skip(at + 1)
        return value, start, at + 1, children, self.text


def dump(value):
    return json.dumps(value, ensure_ascii=False)


def edits(node, key, notes, out, parent=None):
    """Collect (start, end, text) for each value whose rewrite differs, the largest that has to."""
    value, start, end, children, _ = node
    found = []
    rewritten = migrate(value, key, found, parent)
    if rewritten == value:
        notes.extend(found)
        return
    if children is None or is_old(value) or (key in ("text", "while") and isinstance(value, list)):
        notes.extend(found)
        written = dump(rewritten)
        if Spans.padded(node) and written[:1] in "{[":
            written = written[0] + " " + written[1:-1] + " " + written[-1]
        out.append((start, end, written))
        return
    for name, child in children.items():
        edits(child, name if isinstance(value, dict) else key, notes, out, key if isinstance(value, dict) else None)


def rewrite_md(text):
    """(rewritten Markdown, notes): each JSON value it shows, rewritten in place as a document's."""
    notes, out = [], []
    for start, end, _value, key in values_in(text):
        local = []
        edits(Spans(text[start:end]).parse(), key, notes, local, parent_key(text, start))
        out += [(start + a, start + b, written) for a, b, written in local]
    for start, end, replacement in sorted(out, reverse=True):
        text = text[:start] + replacement + text[end:]
    return text, notes


def rewrite_text(text):
    """(rewritten JSON text, notes) keeping every byte outside a rewritten value."""
    node = Spans(text).parse()
    notes, out = [], []
    edits(node, None, notes, out)
    for start, end, replacement in sorted(out, reverse=True):
        text = text[:start] + replacement + text[end:]
    return text, notes


# ------------------------------------------------------------- C string literals

C_STRING = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


def c_unescape(body):
    return re.sub(r'\\(["\\])', r"\1", body)


def c_escape(text):
    return text.replace("\\", "\\\\").replace('"', '\\"')


KEY_BEFORE = re.compile(r'"([^"\\]+)"\s*:\s*$')


def values_in(body):
    """(start, end, value, key) for each JSON object or array in a literal's text, outermost first, the key it is the
    value of when the text shows one."""
    at, found = 0, []
    while at < len(body):
        if body[at] in "{[":
            try:
                value, end = json.JSONDecoder().raw_decode(body, at)
            except ValueError:
                at += 1
                continue
            key = KEY_BEFORE.search(body[:at])
            found.append((at, end, value, key.group(1) if key else None))
            at = end
        else:
            at += 1
    return found


def stacks_at(text, positions, python=False):
    """For each offset of `positions` (ascending) the containers open there in JSON-like `text`, outermost first:
    (offset, bracket, the key it is the value of or None). Strings are skipped whole; in Python, both quotes, triple
    quotes and comments too. One pass for all of them."""
    stack, key, i, out, wanted = [], None, 0, [], list(positions)
    for at in wanted:
        while i < at:
            ch = text[i]
            if python and ch == "#":
                i = text.find("\n", i) % (len(text) + 1)
                continue
            if ch == '"' or (python and ch == "'"):
                close = text[i:i + 3] if python and text[i:i + 3] in ('"""', "'''") else ch
                end = i + len(close)
                while end < len(text) and text[end:end + len(close)] != close:
                    end += 2 if text[end] == "\\" else 1
                word, i = text[i + len(close):end], end + len(close)
                while i < len(text) and text[i] in " \t\r\n":
                    i += 1
                key = word if i < len(text) and text[i] == ":" else key
                continue
            if ch in "{[(":   # an array's items are under its key, as the parser reads them
                stack.append((i, ch, key if key is not None or not stack or stack[-1][1] != "[" else stack[-1][2]))
            elif ch in "}])" and stack:
                stack.pop()
            if ch in "{[(,":
                key = None
            i += 1
        out.append(list(stack))
    return out


def stack_at(text, at, python=False):
    return stacks_at(text, [at], python)[0]


def members_of(text, start, python=False):
    """The member names of the object opening at `start`, at its own level only."""
    names, depth = set(), 0
    for match in re.finditer(r"""("|')((?:[^"'\\\n]|\\.)*)\1\s*:|[{}\[\]()]""", text[start:]):
        token = match.group(0)
        if token in "{[(":
            depth += 1
        elif token in "}])":
            depth -= 1
            if not depth:
                break
        elif depth == 1:
            names.add(match.group(2))
    return names


def rewrite_literal(body, notes):
    """One C string literal's text with each document value in it rewritten."""
    for start, end, value, key in reversed(values_in(body)):
        if is_old(value) and (key is None or kept(value, key, parent_key(body, start))):
            continue   # its key out of sight, or a reference the parser keeps
        found = []
        rewritten = migrate(value, key, found)
        notes.extend(found)
        if rewritten != value:
            body = body[:start] + dump(rewritten) + body[end:]
    return body


def parent_key(text, at):
    """The key of the object the value at `at` sits in."""
    stack = stack_at(text, at)
    return stack[-1][2] if stack and stack[-1][1] == "{" else None


def rewrite_c(text):
    """A C file's embedded documents: in each string literal, each JSON object or array it holds whole."""
    notes = []

    def one(match):
        body = c_unescape(match.group(1))
        if '"' not in body:
            return match.group(0)
        rewritten = rewrite_literal(body, notes)
        return '"' + c_escape(rewritten) + '"' if rewritten != body else match.group(0)

    return C_STRING.sub(one, text), notes


FORM_KEY = re.compile(r"""("|')(\$|expr)\1\s*:""")


def fragment_forms(text, done, python=False):
    """(offset, key) of each `$` or `expr` member outside the whole values `done` covers, judged by what is in sight:
    the key its object is under, that object's container and its own members."""
    found = []
    matches = [m.start() for m in FORM_KEY.finditer(text) if not any(a <= m.start() < b for a, b in done)]
    for stack in stacks_at(text, matches, python):
        if not stack or stack[-1][1] != "{":
            continue   # no object around it: a word, not a member
        key = stack[-1][2]
        parent = stack[-2][2] if len(stack) > 1 and stack[-2][1] == "{" else None
        if key is None or not kept({name: 0 for name in members_of(text, stack[-1][0], python)}, key, parent):
            found.append((stack[-1][0], key or "no key in sight"))
    return sorted(set(found))


def plain_old_forms(value, key=None, parent=None):
    """Whether a parsed document holds an old form the parser refuses: the fast look before the one with lines."""
    if isinstance(value, dict):
        if is_old(value) and not kept(value, key, parent):
            return True
        return any(plain_old_forms(member, name, key) for name, member in value.items())
    if isinstance(value, list):
        return any(plain_old_forms(item, key) for item in value)
    return False


def json_forms(text):
    """(offset, key) of each old form in a JSON document."""
    if not FORM_KEY.search(text) or not plain_old_forms(json.loads(text)):
        return []
    return old_forms(Spans(text).parse())


def text_forms(text):
    """(offset, key) of each old form in the JSON values a text holds (a joined C string, Markdown), then fragments."""
    found, done = [], []
    for start, end, value, key in values_in(text):
        if isinstance(value, (dict, list)):
            found += old_forms(Spans(text[start:end]).parse(), key, parent_key(text, start), at=start)
            done.append((start, end))
    return found + fragment_forms(text, done)


C_RUN = re.compile(r'"(?:[^"\\\n]|\\.)*"(?:\s*"(?:[^"\\\n]|\\.)*")*')


def c_forms(text):
    """(offset, key) of each old form a C file's string literals hold, adjacent literals joined as the compiler joins
    them; each offset that of its literal run's line."""
    found = []
    for run in C_RUN.finditer(text):
        parts = re.findall(r'"((?:[^"\\\n]|\\.)*)"', run.group(0))
        body = c_unescape("".join(parts))
        if "$" in body or "expr" in body:
            found += [(run.start() + line_offset(run.group(0), body, at), key) for at, key in text_forms(body)]
    return found


def line_offset(run, body, at):
    """The offset in literal run `run` of the literal holding byte `at` of its joined text `body`."""
    seen = 0
    for part in re.finditer(r'"((?:[^"\\\n]|\\.)*)"', run):
        seen += len(c_unescape(part.group(1)))
        if seen > at:
            return part.start()
    return len(run) - 1


def py_forms(text):
    """(offset, key) of each dict literal a Python source writes that the parser would refuse, read off its syntax tree:
    its keys, and the key it sits under (a dict's member, a keyword, a subscript assigned, a list's key); a line marked
    `# write-back` (a reference whose key is out of sight) or `# not a value` passes."""
    if not FORM_KEY.search(text):
        return []
    try:
        tree = ast.parse(text)
    except SyntaxError:
        return fragment_forms(text, [], python=True)
    parent = {child: node for node in ast.walk(tree) for child in ast.iter_child_nodes(node)}
    lines = text.split("\n")
    starts = [0]
    for line in lines:
        starts.append(starts[-1] + len(line) + 1)

    def key_of(node):
        up = parent.get(node)
        if isinstance(up, (ast.List, ast.Tuple)):
            return key_of(up)   # an array's items are under its key
        if isinstance(up, ast.Dict):
            return next((k.value for k, v in zip(up.keys, up.values) if v is node and isinstance(k, ast.Constant)), None)
        if isinstance(up, ast.keyword):
            return up.arg
        if isinstance(up, ast.Assign) and isinstance(up.targets[0], ast.Subscript) and isinstance(up.targets[0].slice, ast.Constant):
            return up.targets[0].slice.value
        if isinstance(up, ast.Assign) and isinstance(up.targets[0], ast.Name):
            return up.targets[0].id   # `binding = {...}` is the binding
        return None

    found = []
    for node in ast.walk(tree):
        if not isinstance(node, ast.Dict):
            continue
        names = {k.value for k in node.keys if isinstance(k, ast.Constant) and isinstance(k.value, str)}
        if not names & set(FORMS):
            continue
        value = next(v for k, v in zip(node.keys, node.values) if isinstance(k, ast.Constant) and k.value in FORMS)
        if isinstance(value, ast.Constant) and not isinstance(value.value, str):
            continue   # a table keyed by "expr", not a value
        up = parent.get(node)
        key = key_of(node)
        grand = key_of(up) if isinstance(up, ast.Dict) else None
        if kept({name: 0 for name in names}, key, grand) or re.search(r"# (write-back|not a value)", lines[node.lineno - 1]):
            continue
        found.append((starts[node.lineno - 1], key or "no key in sight"))
    return found


def md_forms(text):
    """Markdown: the JSON values its code holds."""
    return text_forms(text) if FORM_KEY.search(text) else []


FORMS_OF = {".json": json_forms, ".c": c_forms, ".h": c_forms, ".inc": c_forms, ".md": md_forms, ".py": py_forms}
# Files that hold old forms to prove what they do with them; nothing else is let through.
EXEMPT = {
    "tools/valuemigrate.py": "the migration itself: its rules name the old forms",
    "lumilang-engine/host/test/test_luminode.c": "the JSON reader: proves the parser refuses each old form and keeps each reference",
}


def repo_files():
    """Every checked-in file a document, an embedded document, a doc snippet or a generator can be in."""
    listed = subprocess.run(["git", "ls-files", "-z"], capture_output=True, text=True, cwd=ROOT, check=True).stdout
    return [name for name in listed.split("\0") if Path(name).suffix in FORMS_OF and name not in EXEMPT
            and not name.endswith(".state.json") and not name.startswith(DATED)]


DATED = ("research/",)   # dated records of what was, read as history: kept as written


def check(files):
    """Each old form left, as `file:line: key`; how many."""
    left = 0
    for name in files:
        path = Path(name) if Path(name).is_absolute() or Path(name).exists() else ROOT / name
        try:
            text = path.read_text()
            found = FORMS_OF.get(path.suffix, json_forms)(text)
        except (UnicodeDecodeError, ValueError, IndexError, RecursionError):
            continue   # not a document: no JSON to hold a form
        for at, key in found:
            print("%s:%d: an old read form under %r: write it as a value string (tools/valuemigrate.py)"
                  % (name, text.count("\n", 0, at) + 1, key))
        left += len(found)
    return left


# ------------------------------------------------------------------------------- proof

def state_for(path):
    """The state a document is shown with: its sibling `<name>.state.json`, if any."""
    candidate = Path(str(path).replace(".lumi.json", ".state.json"))
    return candidate if candidate != Path(path) and candidate.exists() else None


def render(harness, document, size, state, out_dir, label):
    png, layout = out_dir / (label + ".png"), out_dir / (label + ".json")
    command = [harness, "--doc", str(document), "--size", size, "--out", str(png), "--dump", str(layout)]
    if state:
        command += ["--state", str(state)]
    done = subprocess.run(command, capture_output=True, text=True, timeout=120)
    if done.returncode or not png.exists():
        return None
    return png.read_bytes(), layout.read_bytes()


def prove(files, harness, harness_old, size, against):
    """Each document drawn by main's reader as it was (`against`, else as written) and by this tree's as rewritten."""
    failed = 0
    with tempfile.TemporaryDirectory() as scratch:
        scratch = Path(scratch)
        for path in files:
            text = Path(path).read_text()
            if against:
                shown = subprocess.run(["git", "show", "%s:%s" % (against, path)], capture_output=True, text=True)
                old, new = (shown.stdout if shown.returncode == 0 else None), text
            else:
                old, new = text, rewrite_text(text)[0]
            if old is None or old == new:
                continue
            (scratch / "old.lumi.json").write_text(old)
            (scratch / "new.lumi.json").write_text(new)
            state = state_for(path)
            before = render(harness_old, scratch / "old.lumi.json", size, state, scratch, "old")
            after = render(harness, scratch / "new.lumi.json", size, state, scratch, "new")
            verdict = "unrendered" if not before else "same" if before == after else "DIFFERS"
            failed += verdict == "DIFFERS"
            print("%-10s %s" % (verdict, path))
    return failed


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("verb", choices=["rewrite", "check", "prove", "-"])
    parser.add_argument("files", nargs="*")
    parser.add_argument("--repo", action="store_true", help="check every checked-in file that can hold a document")
    parser.add_argument("--harness", default=str(ROOT / "lumilang/render_harness/build/render_harness"))
    parser.add_argument("--harness-old", help="a render harness built from main, for prove")
    parser.add_argument("--size", default="480x480")
    parser.add_argument("--against", help="prove FILE against its text at this revision (a committed rewrite)")
    args = parser.parse_args()
    if args.verb == "-":
        text, notes = rewrite_text(sys.stdin.read())
        sys.stdout.write(text)
        for note in notes:
            print("valuemigrate: kept: " + note, file=sys.stderr)
        return 1 if notes else 0
    if args.verb == "prove":
        return 1 if prove(args.files, args.harness, args.harness_old or args.harness, args.size, args.against) else 0
    if args.verb == "check":
        left = check(args.files + (repo_files() if args.repo else []))
        if left:
            print("valuemigrate: %d old read form(s) left" % left, file=sys.stderr)
        return 1 if left else 0
    left = 0
    for path in args.files:
        text = Path(path).read_text()
        rewritten, notes = (rewrite_c(text) if path.endswith((".c", ".h", ".inc")) else rewrite_md(text) if path.endswith(".md")
                            else rewrite_text(text))
        if rewritten != text:
            Path(path).write_text(rewritten)
        for note in notes:
            print("%s: kept %s" % (path, note))
        left += len(notes)
    return 1 if left else 0


if __name__ == "__main__":
    sys.exit(main())
