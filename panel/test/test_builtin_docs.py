#!/usr/bin/env python3
"""The panel's own screen documents (panel/main/screens) as screenpack packs them: each entry, and each plain text C
reads (the navigation bar's), reads back as its file minified, every `sys.` verb a document emits is a string
panel/main defines, and the board-settings check's document says what confirm_pattern.c measures for it, the
navigation bar's height navbar.h's inset, the console's line count net_console.c's and the boot screen reads what ui_boot.c writes. No C literal in panel/main
holds a document but the fallbacks below, and no C reads a packed one into a whole text but the files listed.

    python3 panel/test/test_builtin_docs.py          run
    python3 panel/test/test_builtin_docs.py --help   this text

Exits non-zero naming each failure. @req FMT-31
"""
import ast
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# Shown when something failed, so they stay literals: inflating one would need the heap the failure may have taken.
FALLBACKS = {"EMPTY_VIEW", "NOTICE_VIEW", "NVS_DOWN_VIEW"}
MAIN = ROOT / "panel" / "main"
sys.path[:0] = [str(MAIN / "screens"), str(ROOT / "tools" / "lumilangpack")]
import screenpack  # noqa: E402
from lumibundle import read  # noqa: E402


def emitted(value):
    """Every literal `emit` and `submit` verb in a document."""
    if isinstance(value, list):
        for item in value:
            yield from emitted(item)
    elif isinstance(value, dict):
        for key, item in value.items():
            if key in ("emit", "submit") and isinstance(item, str):
                yield item
            yield from emitted(item)


def macro(source, name):
    found = re.search(rf'#define {name}\s+("[^"]*"|[\d.]+)', source)
    return found.group(1).strip('"') if found else None


def plain_texts():
    """builtin_plain.inc's rows read back as C would: name -> text."""
    rows = re.findall(r'^\{"(\w+)", (".*")\},$', screenpack.plain(), re.M)
    return {name: ast.literal_eval("b" + literal) for name, literal in rows}


def same_but_blanks(doc, data):
    """Whether `data` is `doc` minified, but for blanks; a word quoted in an expression keeps its own."""
    def words(value):
        return [re.findall(r"'[^']*'", part) for text in strings(value) for part in re.findall(r"\{[^{}]*\}", text)]
    whole = json.dumps(doc, separators=(",", ":"), ensure_ascii=False)
    return data.decode().replace(" ", "") == whole.replace(" ", "") and words(doc) == words(json.loads(data))


def verbs_taken(sources):
    """The verbs a built-in document may send: panel/main's defines, and what local-edit compares with for its sheet."""
    defined = set(re.findall(r'#define \w+\s+"(sys\.[^"]*)"', "".join(sources.values())))
    over = re.search(r'PLUG_VERB_OVER "([^"]+)"', (ROOT / "panel/components/plug/include/plug.h").read_text(encoding="utf-8")).group(1)
    agent = (ROOT / "plugin/plugins/local-edit/local_edit_session.c").read_text(encoding="utf-8")
    return defined | {over + word for word in re.findall(r'strcmp\(verb, "(\w+)"\)', agent)}   # the sheet's presses go to that plugin


def entry_failures(sources):
    """Each entry and plain text against its file, and its verbs against verbs_taken()."""
    defined = verbs_taken(sources)
    _, entries = read(screenpack.bundle())
    plain = plain_texts()
    found = [(entry.name, data, entry.codec == "deflate") for entry, data in entries]
    found += [(name, text, True) for name, text in plain.items()]
    files = {path.name.removesuffix(".lumi.json"): path for path in screenpack.documents()}
    if sorted(name for name, _, _ in found) != sorted(files) or sorted(plain) != sorted(screenpack.PLAIN):
        yield (f"the bundle holds {sorted(entry.name for entry, _ in entries)}, the plain texts {sorted(plain)}, "
               f"the directory {sorted(files)}")
    for name, data, packed in found:
        doc = json.loads(screenpack.substituted(files[name].read_text(encoding="utf-8")))
        if not same_but_blanks(doc, data) or not packed:
            yield f"{name}: the {'plain text' if name in plain else 'deflated entry'} is not its file minified, but for blanks"
        yield from (f"{name}: emits {verb}, which no #define in panel/main names"
                    for verb in emitted(doc) if verb.startswith("sys.") and verb not in defined)


def confirm_failures(sources):
    """The board-settings check's document against what confirm_pattern.c measures and screen_confirm.h counts."""
    confirm = (MAIN / "screens" / "confirm.lumi.json").read_text(encoding="utf-8")
    for name in ("TITLE_TEXT", "FOOTER_TEXT"):
        if f'"{macro(sources["confirm_pattern.c"], name)}"' not in confirm:
            yield f"confirm: the document does not draw confirm_pattern.c's {name}"
    if f"of {macro(sources['screen_confirm.h'], 'CONFIRM_MISSES')})" not in confirm:
        yield "confirm: the document's miss count is not screen_confirm.h's CONFIRM_MISSES"


def node(value, key, wanted):
    """The first node in a document whose `key` is `wanted`."""
    if isinstance(value, list):
        return next(filter(None, (node(item, key, wanted) for item in value)), None)
    if isinstance(value, dict):
        if value.get(key) == wanted:
            return value
        return next(filter(None, (node(item, key, wanted) for item in value.values())), None)
    return None


def layer_failures(sources):
    """The layer documents against the sizes the C beside them counts on."""
    navigation = json.loads((MAIN / "screens" / "sys_nav.lumi.json").read_text(encoding="utf-8"))
    inset = float(macro(sources["navbar.h"], "NAVBAR_TARGET_MM")) + 2 * float(macro(sources["navbar.h"], "NAVBAR_PAD_MM"))
    if (node(navigation, "id", "nav_bar") or {}).get("height") != f"{inset:g}mm":
        yield f"sys_nav: the bar is not navbar.h's inset of {inset:g}mm"
    settings = json.loads((MAIN / "screens" / "sys_settings.lumi.json").read_text(encoding="utf-8"))
    looks = [option["value"] for option in (node(settings, "id", "set_look") or {}).get("options", [])]
    directions = list(json.loads((MAIN.parent.parent / "lumilang" / "theme.json").read_text(encoding="utf-8"))["directions"])
    if looks != directions:   # @req UI-194
        yield f"sys_settings: the Theme field offers {looks}, not theme.json's directions {directions}"
    modes = [option["value"] for option in (node(settings, "id", "set_mode") or {}).get("options", [])]
    names = re.search(r"MODE_NAMES\[\] = \{([^}]*)\}", sources["theme_choice.c"])
    if not names or modes != re.findall(r'"(\w+)"', names.group(1)):
        yield f"sys_settings: the Light or dark field offers {modes}, not theme_choice.c's MODE_NAMES"
    asked = [child.get("id") for child in (node(settings, "id", "set_forget_ask") or {}).get("children", [])]
    if asked != ["set_forgetc", "set_forget_no", "set_forget_go"]:   # @req SEC-36: the question opens where its row was tapped
        yield f"sys_settings: the forget question holds {asked}; a double tap on its row must meet Cancel, not the button that forgets"
    console = json.loads((MAIN / "screens" / "sys_console.lumi.json").read_text(encoding="utf-8"))
    if (node(console, "id", "sys_lines") or {}).get("max-lines") != int(macro(sources["net_console.c"], "LINES")):
        yield "sys_console: the strip's max-lines is not net_console.c's LINES"


def loader_failures(sources):
    """A layer loaded past builtin_layer(), which alone closes one whose load was refused."""
    for name, source in sources.items():
        if name != "builtin_doc.c" and "lumilang_layer_load(" in source:
            yield f"{name}: loads a layer itself; builtin_layer() closes it when the load is refused"


def boot_failures(sources):
    """The boot screen against the state ui_boot.c writes: each key it writes, the document reads. @req UI-210"""
    written = re.search(r'snprintf\(state, room, "((?:[^"\\]|\\.)*)"', sources["ui_boot.c"])
    keys = re.findall(r'\\"(\w+)\\":', written.group(1)) if written else []
    if sorted(keys) != ["start", "status", "still", "version"]:
        yield f"boot: ui_boot.c writes {keys}, not status, version, still and start"
    document = json.loads((MAIN / "screens" / "boot.lumi.json").read_text(encoding="utf-8"))
    tap = document["root"].get("on", {}).get("tap")
    handled = re.search(r'#define SETTINGS_VERB "([^"]+)"', sources["ui_boot.c"])
    if not handled or tap != handled.group(1):
        yield f"boot: a tap anywhere emits {tap!r}, not the verb ui_boot.c opens settings for"
    read = set()
    for value in strings(document):
        for expression in re.findall(r"\{([^{}]*)\}", value):
            read.update(re.findall(r"(?<![\w.'])[a-z_]\w*", expression))
    yield from (f"boot: the document reads no {key}, which ui_boot.c writes" for key in keys if key not in read)


def strings(value):
    """Every string in a document, keys left out."""
    if isinstance(value, str):
        yield value
    elif isinstance(value, (list, dict)):
        for item in value.values() if isinstance(value, dict) else value:
            yield from strings(item)


# Where a packed document's whole decoded text may still stand, and in how many calls; the reasons are in FMT-31's note.
WHOLE_TEXTS = {"panel/main/plug_bundle.c": 2,   # a stored app's script and document, joined
               "plugin/plugins/python-host/python_host.c": 1}   # the question before an app runs, completed in its text
WHOLE_READERS = re.compile(r"\blumibundle_read\s*\(|\bplug_builtin\s*\((?!const char|[^;]*plug_doc_sink)|\bbuiltin_read\s*\((?!const char)")


def whole_texts():
    """A call that reads a packed document into one text, beyond the counted ones: it is to be poured."""
    for folder in ("panel/main", "panel/components", "plugin/plugins", "plugin/caps"):
        for path in sorted((ROOT / folder).rglob("*.[chi]*")):
            name = path.relative_to(ROOT)
            if path.suffix not in (".c", ".h", ".inc") or "test" in name.parts or path.name.startswith("test_"):
                continue
            source = re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(encoding="utf-8"), flags=re.S)
            calls = len(WHOLE_READERS.findall(source))
            if calls != WHOLE_TEXTS.get(str(name), 0):
                yield (f"{name}: {calls} calls unpack a document into one text, {WHOLE_TEXTS.get(str(name), 0)} are listed; "
                       "pour it into the parse (builtin_document(), lumibundle_pour())")


def failures():
    sources = {path.name: path.read_text(encoding="utf-8") for path in MAIN.glob("*.[ch]")}
    yield from entry_failures(sources)
    yield from confirm_failures(sources)
    yield from layer_failures(sources)
    yield from loader_failures(sources)
    yield from boot_failures(sources)
    yield from whole_texts()
    for name, source in sources.items():
        for literal in re.findall(r'const char\s*\*?\s*(\w+)(?:\[\])?\s*=\s*"\{\\"lumilang\\"', source):
            if literal not in FALLBACKS:
                yield f"{name}: {literal} is a document as a C literal; it belongs in panel/main/screens"


def main():
    if {"-h", "--help"} & set(sys.argv[1:]):
        print(__doc__)
        return 0
    found = list(failures())
    for line in found:
        print(f"FAIL {line}")
    print(f"test_builtin_docs: {len(screenpack.documents())} documents, {len(found)} failed")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
