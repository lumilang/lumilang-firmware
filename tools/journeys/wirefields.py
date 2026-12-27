#!/usr/bin/env python3
"""wirefields — every field the flashing page reads off a board line is a field some firmware prints, and no stand-in prints one that none does.

`tools/linecheck.py` checks line *types*: that something prints `{"t":"panel"}` at all. It reads `tools/fpflow.js` and
not `tools/mksite.py`, and it never looks inside a line. Both halves of that gap hid one fault for as long as the page
has existed: `mksite.py` calls `onPanelIdentity(msg)` only `if (msg.mac)`, and `panel_setup_announce()` prints no MAC
and never will, because a MAC is identity (SEC-24). The page therefore never processed a panel announce from a real
board; `tools/panelsim.js` put a `mac` in every announce it made up, so every test agreed with the page instead of with
the firmware.

    wirefields.py check      fail on a field read for a line type that no firmware prints, a stand-in field no firmware
                             prints, or a stand-in that cannot withhold an answer the firmware prints only sometimes
    wirefields.py record     rewrite the baseline after a finding is fixed (CI-10: name the cause in the PR)
    wirefields.py list       every line type with the fields printed, the fields read and the fields a stand-in makes up
    wirefields.py selftest   fixtures: proves `check` fails on a reader and on a stand-in that invent a field

A check that finds no emitters, no readers or no stand-in lines has not run, and fails.  @req WEB-34 @req WEB-111
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EMITTER_DIRECTORIES = ("probe/main", "probe/components", "panel/main", "components")
READER_FILES = ("tools/mksite.py", "tools/fpflow.js")
STAND_IN_FILES = ("tools/panelsim.js", "tools/pageharness.js", "tools/journeys/panel_console_serve.c")
GAPS_FILE = Path(__file__).resolve().parent / "wire-gaps.json"
BASELINE_FILE = Path(__file__).resolve().parent / "wire-baseline.json"

LITERAL = re.compile(r'"((?:[^"\\]|\\.)*)"')
JOINABLE = re.compile(r'(\s|/\*.*?\*/|//[^\n]*)*', re.S)
LINE_START = re.compile(r'\{"t":"(\w+)"')
JSON_KEY = re.compile(r'"(\w+)":')
CASE_LABEL = re.compile(r"case\s+'(\w+)'\s*:")
PAGE_MADE = re.compile(r"\{\s*t:\s*['\"](\w+)['\"]")


# ---- what the firmware prints ------------------------------------------------------------------

# The chip key is written by one helper in every firmware (HW-275), so the format that prints it holds only a %s.
CHIP_KEY_HELPER = "bfp_chip_key_json("
EMIT_CALL = re.compile(r'\bemitf?\((?:[^;"]|"(?:\\.|[^"\\])*")*;|\bprobe_emitf\((?:[^;"]|"(?:\\.|[^"\\])*")*;')
CALL_TYPE = re.compile(r'\{\\"t\\":\\"(\w+)')


def without_comments(text):
    """`text` with comments and character literals blanked out, newlines kept, so a stray quote in either cannot
    desync the string-literal scan (panel_wifi.c did exactly that and the wifi line's fields went missing)."""
    out, index, length = [], 0, len(text)
    while index < length:
        two = text[index:index + 2]
        if two == "/*":
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            out.append(re.sub(r"[^\n]", " ", text[index:end]))
            index = end
        elif two == "//":
            end = text.find("\n", index)
            end = length if end < 0 else end
            out.append(" " * (end - index))
            index = end
        elif text[index] == '"':
            end = index + 1
            while end < length and text[end] != '"':
                end += 2 if text[end] == "\\" else 1
            out.append(text[index:min(end + 1, length)])
            index = min(end + 1, length)
        elif text[index] == "'":
            end = index + 1
            while end < length and text[end] != "'":
                end += 2 if text[end] == "\\" else 1
            out.append(" " * (min(end + 1, length) - index))
            index = min(end + 1, length)
        else:
            out.append(text[index])
            index += 1
    return "".join(out)


def joined_literals(source):
    """Every C string literal of `source`, adjacent literals concatenated as the compiler joins them, unescaped."""
    text = without_comments(source)
    pieces, previous_end, run = [], None, []
    for literal in LITERAL.finditer(text):
        between = text[previous_end:literal.start()] if previous_end is not None else None
        if between is not None and JOINABLE.fullmatch(between):
            run.append(literal[1])
        else:
            if run:
                pieces.append("".join(run))
            run = [literal[1]]
        previous_end = literal.end()
    if run:
        pieces.append("".join(run))
    return [piece.replace('\\"', '"') for piece in pieces]


def printed_fields(root):
    """line type -> {field: 'path:line'} for every field a firmware source prints in a line of that type."""
    printed = {}
    for directory in EMITTER_DIRECTORIES:
        base = root / directory
        if not base.is_dir():
            continue
        for source in sorted(base.rglob("*.c")):
            text = source.read_text(errors="replace")
            offsets = _line_offsets(text)
            for literal in joined_literals(text):
                for start in LINE_START.finditer(literal):
                    where = f"{source.relative_to(root)}:{_line_of(text, literal, offsets)}"
                    fields = printed.setdefault(start[1], {})
                    for key in JSON_KEY.finditer(literal[start.start():]):
                        fields.setdefault(key[1], where)
            for call in EMIT_CALL.finditer(without_comments(text)):
                kind = CALL_TYPE.search(call[0])
                if kind and CHIP_KEY_HELPER in call[0]:
                    printed.setdefault(kind[1], {}).setdefault("chip", f"{source.relative_to(root)}:{_line_at(call.start(), offsets)}")
    return printed


def _line_offsets(text):
    return [index for index, character in enumerate(text) if character == "\n"]


def _line_of(text, literal, offsets):
    """The 1-based line of the first piece of `literal` in `text`, or 0 when the glue moved it out of reach."""
    head = literal[:24].replace('"', '\\"')
    at = text.find(head)
    return _line_at(at, offsets) if at >= 0 else 0


def _line_at(at, offsets):
    """The 1-based line holding byte `at`."""
    lower, upper = 0, len(offsets)
    while lower < upper:
        middle = (lower + upper) // 2
        if offsets[middle] < at:
            lower = middle + 1
        else:
            upper = middle
    return lower + 1


# ---- what the page reads -----------------------------------------------------------------------

def _body_after(text, open_brace):
    """The text between `open_brace` (the index of a `{`) and its matching `}`."""
    depth, index = 0, open_brace
    while index < len(text):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[open_brace + 1:index]
        index += 1
    return text[open_brace + 1:]


def _function_body(text, name, parameter_out):
    """The body of `function name(parameter)` and the parameter's own name, or (None, None)."""
    found = re.search(r"function\s+" + re.escape(name) + r"\s*\(\s*(\w+)\s*[,)]", text)
    if not found:
        found = re.search(re.escape(name) + r"\s*=\s*(?:async\s+)?(?:function\s*)?\(\s*(\w+)\s*[,)]\s*(?:=>)?", text)
    if not found:
        return None, None
    opening = text.find("{", found.end() - 1)
    if opening < 0:
        return None, None
    parameter_out.append(found[1])
    return _body_after(text, opening), found[1]


def read_fields(root):
    """line type -> {field: 'path:line'} for every field the page reads off a line of that type."""
    read, page_made = {}, set()
    for relative in READER_FILES:
        path = root / relative
        text = path.read_text(errors="replace")
        page_made.update(match[1] for match in PAGE_MADE.finditer(text))
        offsets = _line_offsets(text)
        for switch in re.finditer(r"switch\s*\(\s*(\w+)\.t\s*\)\s*\{", text):
            message = switch[1]
            body = _body_after(text, switch.end() - 1)
            labels = [(label.start(), label[1]) for label in CASE_LABEL.finditer(body)] + [(len(body), None)]
            for (start, kind), (end, _) in zip(labels, labels[1:]):
                if kind is None:
                    continue
                chunk = body[start:end]
                where = f"{relative}:{_line_at(switch.end() + start, offsets)}"
                fields = read.setdefault(kind, {})
                for field in re.findall(r"(?<![\w.])" + re.escape(message) + r"\.(\w+)", chunk):
                    fields.setdefault(field, where)
                for field in re.findall(r"'(\w+)'\s+in\s+" + re.escape(message), chunk):
                    fields.setdefault(field, where)
                # One hop: a case that hands the whole line to a function reads whatever that function reads off it.
                for called in set(re.findall(r"(\w+)\(\s*" + re.escape(message) + r"\s*\)", chunk)):
                    taken = []
                    inner, parameter = _function_body(text, called, taken)
                    if not inner:
                        continue
                    for field in re.findall(r"(?<![\w.])" + re.escape(parameter) + r"\.(\w+)", inner):
                        fields.setdefault(field, f"{relative}:{called}()")
    return read, page_made


# ---- what a stand-in makes up ------------------------------------------------------------------

def stand_in_fields(root):
    """line type -> {field: 'path:line'} for every field a stand-in panel or probe prints."""
    made = {}
    for relative in STAND_IN_FILES:
        path = root / relative
        if not path.exists():
            raise SystemExit(f"wirefields: {relative} is not there, so a stand-in nobody checked would pass")
        text = path.read_text(errors="replace")
        offsets = _line_offsets(text)
        if relative.endswith(".c"):
            # A stand-in in C prints the firmware's own lines, escaped as the firmware writes them.
            for literal in joined_literals(text):
                for start in LINE_START.finditer(literal):
                    where = f"{relative}:{_line_of(text, literal, offsets)}"
                    fields = made.setdefault(start[1], {})
                    for key in JSON_KEY.finditer(literal[start.start():]):
                        fields.setdefault(key[1], where)
            continue
        for start in re.finditer(r"\{\s*t:\s*'(\w+)'", text):
            body = _body_after(text, text.rfind("{", 0, start.end()))
            where = f"{relative}:{_line_of(text, text[start.start():start.start() + 30], offsets)}"
            fields = made.setdefault(start[1], {})
            for field in re.findall(r"(?:^|[,{]\s*)(\w+)\s*:", body):
                fields.setdefault(field, where)
    return made


# ---- what the firmware repeats, and whether a stand-in repeats it ------------------------------

PERIOD_USE = re.compile(r"vTaskDelay\(\s*pdMS_TO_TICKS\(\s*(\w+)\s*\)\s*\)")
PERIOD_DEFINE = re.compile(r"#define\s+(\w+)\s+(\d+)")
FOREVER = re.compile(r"for\s*\(\s*;\s*;\s*\)|while\s*\(\s*(?:1|true)\s*\)")
# The same line start as LINE_START, but in C source, where its quotes are still escaped.
LINE_START_IN_SOURCE = re.compile(r'\{\\"t\\":\\"(\w+)\\"')
NEAR = 1200


def repeated_lines(root):
    """line type -> (constant, milliseconds, where) for every line a firmware task repeats on a timer for ever.

    Read from the firmware rather than restated here, so a period that changes in the firmware changes this check
    with it. A stand-in board that prints such a line once, or on another period, is a board no person owns."""
    repeated = {}
    for directory in EMITTER_DIRECTORIES:
        base = root / directory
        if not base.is_dir():
            continue
        for source in sorted(base.rglob("*.c")):
            text = without_comments(source.read_text(errors="replace"))
            defines = {name: int(value) for name, value in PERIOD_DEFINE.findall(text)}
            offsets = _line_offsets(text)
            for use in PERIOD_USE.finditer(text):
                milliseconds = defines.get(use[1])
                if milliseconds is None:
                    continue
                # The lines this delay repeats are the ones inside its own loop, between the loop's head and the
                # delay itself. A window of fixed width would take in a neighbouring function's lines as well.
                loops = [found for found in FOREVER.finditer(text[max(0, use.start() - NEAR):use.start()])]
                if not loops:
                    continue          # a one-off wait, not a line the board keeps saying
                window = text[max(0, use.start() - NEAR) + loops[-1].end():use.end()]
                where = f"{source.relative_to(root)}:{_line_at(use.start(), offsets)}"
                for kind in LINE_START_IN_SOURCE.findall(window):
                    repeated.setdefault(kind, (use[1], milliseconds, where))
    return repeated


def stand_in_repeat_of(root, relative, kind, constant, milliseconds):
    """What a stand-in does with a line the firmware repeats: 'the constant', a number of milliseconds, or None."""
    text = (root / relative).read_text(errors="replace")
    if relative.endswith(".c"):
        # One translation unit with the firmware: naming its constant is the only way the period cannot drift.
        return "the constant" if re.search(rf"\b{re.escape(constant)}\b", text) else None
    for repeat in re.finditer(r"(?:setInterval|setTimeout)\s*\(", text):
        window = text[repeat.start():repeat.start() + NEAR]
        if not re.search(rf"t:\s*'{kind}'|\"t\":\s*\"{kind}\"", window):
            continue
        period = re.search(r",\s*(\d{3,6})\s*\)", window)
        if period:
            return int(period[1])
    every = re.search(rf"{kind}[^\n]*?(\d{{3,6}})\s*(?:\)|,)", text)
    return int(every[1]) if every else None


# A stand-in's own answer where a test passed none: `chip: opts.chip || 'ESP32-S3'` gave an S3 to every test that
# deliberately passed no chip, so the page's no-identity branch could not be reached at all. A stand-in that can
# withhold an answer but is stopped from doing so by a default is worse than one that cannot: it looks reachable.
STAND_IN_DEFAULT = re.compile(r"""(\w+)\s*[:=]\s*(?:opts|options|o)\.(\w+)\s*\|\|\s*('[^']*'|"[^"]*")""")


def default_findings(root, printed):
    """Every stand-in field that is defaulted from its options, where the firmware prints that field on some line."""
    wire = {field for fields in printed.values() for field in fields}
    out = []
    for relative in STAND_IN_FILES:
        path = root / relative
        if not path.exists() or relative.endswith(".c"):
            continue          # a C stand-in shares the firmware's own emit; there is no option to default
        text = path.read_text(errors="replace")
        offsets = _line_offsets(text)
        for found in STAND_IN_DEFAULT.finditer(text):
            name, option, literal = found[1], found[2], found[3]
            if name not in wire and option not in wire:
                continue      # a harness option, not a field any firmware prints
            out.append((name, "the default", f"{relative}:{_line_at(found.start(), offsets)}",
                        f"answers `{name}` with {literal} when a test passes none, so no test can be a board that does "
                        f"not answer it, and the page's branch for one cannot be reached"))
    return out


def period_findings(root):
    """Every stand-in that prints a line the firmware repeats, and does not repeat it the same way."""
    repeated, made = repeated_lines(root), stand_in_fields(root)
    if not repeated:
        raise SystemExit("wirefields: no repeated firmware line was found, so the period check did not run")
    out = []
    for kind, (constant, milliseconds, where) in sorted(repeated.items()):
        for relative in STAND_IN_FILES:
            if kind not in made or not any(relative in seen for seen in made[kind].values()):
                continue
            got = stand_in_repeat_of(root, relative, kind, constant, milliseconds)
            if got == "the constant" or got == milliseconds:
                continue
            said_got = "says it once" if got is None else f"repeats it every {got} ms"
            out.append((kind, "the period", f"{relative}", f"{said_got}, where the firmware repeats a `{kind}` line "
                        f"every {milliseconds} ms ({constant}, {where}), so a page that attaches late hears nothing"))
    return out


# ---- the check ---------------------------------------------------------------------------------

def gaps():
    if not GAPS_FILE.exists():
        return {}
    return json.loads(GAPS_FILE.read_text())


def baseline():
    """The findings this tree already had when the check was written: a ratchet, so the count can only fall."""
    if not BASELINE_FILE.exists():
        return []
    return json.loads(BASELINE_FILE.read_text())["known"]


def invented(seen, printed, allowed, who, skip=()):
    """Every field of `seen` that the firmware prints no line type for, as (kind, field, where, who)."""
    out = []
    for kind, fields in sorted(seen.items()):
        if kind in skip or kind not in printed:
            continue          # a type the page makes itself, or one linecheck.py already fails on
        for field, where in sorted(fields.items()):
            if field not in printed[kind] and f"{kind}.{field}" not in allowed:
                out.append((kind, field, where, who))
    return out


def findings(root):
    """Every way a page or a stand-in disagrees with the firmware: a field no firmware prints, a line the firmware repeats
    that a stand-in does not, and an answer a stand-in cannot withhold. Returned as (kind, field, where, who)."""
    printed, (read, page_made) = printed_fields(root), read_fields(root)
    made = stand_in_fields(root)
    if not printed or not read or not made:
        raise SystemExit("wirefields: no emitters, no readers or no stand-in lines were found, so nothing was checked")
    allowed = gaps()
    out = (invented(read, printed, allowed, "the page reads", skip=page_made)
           + invented(made, printed, allowed, "a stand-in prints"))
    for kind, field, where, who in period_findings(root) + default_findings(root, printed):
        if f"{kind}.{field}" not in allowed:
            out.append((kind, field, where, who))
    return out


def said(finding):
    kind, field, where, who = finding
    if field in ("the period", "the default"):
        return f"{where}: a stand-in {who}"
    return f'{where}: {who} `{field}` off a `{kind}` line, and no firmware prints it'


def keyed(finding):
    """The baseline's key: the file, the line type and the field, with no line number in it, so an edit somewhere else
    in the same file does not churn the ratchet."""
    kind, field, where, who = finding
    return f'{where.split(":")[0]} {kind}.{field} {"read" if who.startswith("the page") else "printed by a stand-in"}'


def command_check(root):
    found = findings(root)
    known = set(baseline())
    fresh = [one for one in found if keyed(one) not in known]
    for one in found:
        print(("" if keyed(one) in known else "NEW  ") + said(one))
    gone = sorted(known - {keyed(one) for one in found})
    for line in gone:
        print("FIXED, take it off the baseline: " + line)
    for name, reason in sorted(gaps().items()):
        print(f"allowed: {name} \u2014 {reason}")
    if fresh:
        print(f"wirefields: {len(fresh)} disagreement(s) with the firmware that are new, of {len(found)} in all")
        return 1
    if gone:
        print(f"wirefields: {len(gone)} baseline finding(s) fixed; run `wirefields.py record` and name the cause in the PR")
        return 1
    if found:
        print(f"wirefields: no new findings; {len(found)} on the baseline, each a field no firmware prints, or a line a stand-in does not repeat as the firmware does")
        return 0
    print("wirefields: every field read and every field a stand-in prints has a firmware that prints it")
    return 0


def command_record(root):
    found = sorted(keyed(one) for one in findings(root))
    BASELINE_FILE.write_text(json.dumps({
        "why": "Fields the page reads, or a stand-in prints, that no firmware prints. A ratchet: this list only shrinks.",
        "known": found}, indent=2) + "\n")
    print(f"wirefields: {len(found)} finding(s) recorded in {BASELINE_FILE.name}")
    return 0


def command_list(root):
    printed, (read, _) = printed_fields(root), read_fields(root)
    made = stand_in_fields(root)
    for kind in sorted(set(printed) | set(read) | set(made)):
        print(kind)
        print("  printed  :", " ".join(sorted(printed.get(kind, {}))) or "-")
        print("  read     :", " ".join(sorted(read.get(kind, {}))) or "-")
        print("  stand-in :", " ".join(sorted(made.get(kind, {}))) or "-")
    return 0


FIXTURE_FIRMWARE = '''
#define UNSET_PERIOD_MS 5000
void say(void) {
    emit("{\\"t\\":\\"panel\\",\\"chip\\":\\"%s\\",\\"cfg\\":\\"%s\\"}", model, stored);
}
static void unset_report_task(void *why) {
    for (;;) {
        emit("{\\"t\\":\\"needcfg\\",\\"why\\":\\"%s\\"}", (const char *) why);
        vTaskDelay(pdMS_TO_TICKS(UNSET_PERIOD_MS));
    }
}
'''
FIXTURE_READER_GOOD = """
  switch (msg.t) {
    case 'panel': S.chip = msg.chip; if (msg.cfg) settled(msg); break;
  }
"""
FIXTURE_READER_BAD = """
  switch (msg.t) {
    case 'panel': if (msg.mac) { S.panelMac = msg.mac; settled(msg); } break;
  }
"""
FIXTURE_STAND_IN_GOOD = ("  this.say({t: 'panel', chip: this.chip, cfg: this.cfg});\n"
                         "  setInterval(() => this.say({t: 'needcfg', why: 'none'}), 5000);\n")
# A field the firmware prints, defaulted where the stand-in was handed nothing: the branch under test cannot be reached.
FIXTURE_DEFAULTED = ("  this.say({t: 'panel', chip: this.chip, cfg: this.cfg});\n"
                     "  const chip = opts.chip || 'ESP32-S3';\n"
                     "  setTimeout(() => this.say({t: 'needcfg', why: 'nothing'}), 5000);\n")
FIXTURE_STAND_IN_BAD = ("  this.say({t: 'panel', mac: this.mac, chip: this.chip, cfg: this.cfg});\n"
                        "  setInterval(() => this.say({t: 'needcfg', why: 'none'}), 5000);\n")
# A board that says a repeated line once, and one that says it on a period of its own: both are boards nobody owns.
FIXTURE_SAYS_IT_ONCE = ("  this.say({t: 'panel', chip: this.chip, cfg: this.cfg});\n"
                                 "  this.say({t: 'needcfg', why: 'none'});\n")
FIXTURE_OWN_PERIOD = ("  this.say({t: 'panel', chip: this.chip, cfg: this.cfg});\n"
                               "  setInterval(() => this.say({t: 'needcfg', why: 'none'}), 3000);\n")


# The C stand-in of the fixture tree: it names the firmware's own period constant, which is the only way a stand-in
# in one translation unit with the firmware can keep that period.
FIXTURE_CONSOLE_SERVE = '''
static void say_needcfg(void) {
    emit("{\\"t\\":\\"needcfg\\",\\"why\\":\\"%s\\"}", why);
}
static void wait(void) { poll(&waiting, 1, UNSET_PERIOD_MS); }
'''


def command_selftest(root):
    """Both halves of the check must go red on a tree that invents a field, and green on one that does not."""
    import tempfile
    failures = []
    for name, reader, stand_in, want in (("a reader that invents a field", FIXTURE_READER_BAD, FIXTURE_STAND_IN_GOOD, 1),
                                         ("a stand-in that invents a field", FIXTURE_READER_GOOD, FIXTURE_STAND_IN_BAD, 1),
                                         ("a stand-in that says a repeated line once", FIXTURE_READER_GOOD, FIXTURE_SAYS_IT_ONCE, 1),
                                         ("a stand-in that repeats it on a period of its own", FIXTURE_READER_GOOD, FIXTURE_OWN_PERIOD, 1),
                                         ("a stand-in with a default where the firmware can say nothing", FIXTURE_READER_GOOD, FIXTURE_DEFAULTED, 1),
                                         ("a tree that invents nothing and keeps the firmware's period", FIXTURE_READER_GOOD, FIXTURE_STAND_IN_GOOD, 0)):
        with tempfile.TemporaryDirectory() as where:
            tree = Path(where)
            (tree / "panel" / "main").mkdir(parents=True)
            (tree / "tools").mkdir()
            (tree / "panel" / "main" / "panel_setup.c").write_text(FIXTURE_FIRMWARE)
            (tree / "tools" / "mksite.py").write_text(reader)
            (tree / "tools" / "fpflow.js").write_text("")
            (tree / "tools" / "panelsim.js").write_text(stand_in)
            (tree / "tools" / "pageharness.js").write_text("")
            (tree / "tools" / "journeys").mkdir(parents=True, exist_ok=True)
            (tree / "tools" / "journeys" / "panel_console_serve.c").write_text(FIXTURE_CONSOLE_SERVE)
            got = len(findings(tree))
            if bool(got) != bool(want):
                failures.append(f"{name}: wanted {'a finding' if want else 'none'}, got {got}")
            else:
                print(f"selftest: {name} -> {got} finding(s), as it must")
    for failure in failures:
        print("selftest FAILED:", failure)
    return 1 if failures else 0


def main(argv):
    verb = argv[1] if len(argv) > 1 else "check"
    if verb in ("-h", "--help", "help"):
        print(__doc__.strip())
        return 0
    if verb == "check":
        return command_check(ROOT)
    if verb == "record":
        return command_record(ROOT)
    if verb == "list":
        return command_list(ROOT)
    if verb == "selftest":
        return command_selftest(ROOT)
    print(f"wirefields: no verb `{verb}`; try --help")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
