#!/usr/bin/env python3
"""screenpack - the panel's own screen documents as one FMT-14 bundle, each entry minified and deflated.

    python3 panel/main/screens/screenpack.py <directory>   write <directory>/builtin_docs.inc and builtin_plain.inc
        [--without NAME ...]                              leave those screens out (an image that never shows them)
    python3 panel/main/screens/screenpack.py --cached      print a cached directory holding them, for the host tiers

Every <name>.lumi.json beside this file becomes the entry <name>; builtin_doc.c includes builtin_docs.inc (the
bundle as C bytes) and pours one entry into the parse through a 4 KB window. A document
in PLAIN is no entry: builtin_plain.inc holds its minified text as a C string, loaded with no inflate. A string
"$NAME" for a MACROS name becomes its #define's value and unit (a number when it has none), so the C's copy is the only one. Exit 0 wrote or
printed, 2 could not (a file that is not JSON, or a macro not found, is named). @req FMT-31
"""
import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(ROOT / "tools" / "lumilangpack"), str(ROOT / "tools")]
import fetchdep  # noqa: E402
from lumilangpack import minified  # noqa: E402
from lumibundle import Entry, pack  # noqa: E402

OUT, PLAIN_OUT = "builtin_docs.inc", "builtin_plain.inc"
# Inflating borrows about 11 KB of heap; a navigation bar that fails to load leaves the panel without back and home.
PLAIN = ("sys_nav",)
MACROS = {"NAVBAR_TARGET_MM": ("navbar.h", "mm"), "WIFI_ROWS": ("ui_wifi.c", "")}


def documents():
    return sorted(HERE.glob("*.lumi.json"))


def substituted(text):
    """`text` with each "$NAME" string of MACROS as its header's #define with the unit."""
    for name, (header, unit) in MACROS.items():
        found = re.search(rf"#define {name}\s+([\d.]+)", (HERE.parent / header).read_text(encoding="utf-8"))
        if not found:
            raise OSError(f"panel/main/{header} defines no {name}")
        value = f"{float(found.group(1)):g}"
        text = text.replace(f'"${name}"', f'"{value}{unit}"' if unit else value)   # no unit: a JSON number
    left = re.search(r'"\$([A-Z][A-Z0-9_]*)"', text)
    if left:
        raise OSError(f"{left.group(1)} is no name in screenpack's MACROS")
    return text


def unspaced(value, whole=False):
    """`value` with the blanks beside its expressions' operators dropped, quoted words and text outside braces kept:
    the panel holds an expression as it is written. Not beside `-`, `%` or `:`, which mean something else without."""
    if isinstance(value, dict):
        return {key: unspaced(item, key == "expr") for key, item in value.items()}
    if isinstance(value, list):
        return [unspaced(item) for item in value]
    if not isinstance(value, str):
        return value
    if not whole:
        return re.sub(r"\{([^{}]*)\}", lambda found: "{" + unspaced(found[1], True) + "}", value)
    words = re.split(r"('(?:[^'\\]|\\.)*')", value)
    return "".join(word if at % 2 else re.sub(r" *([*/+,()<>=!&|?]+) *", r"\1", word) for at, word in enumerate(words))


def texts(without=()):
    """Each document's name and its minified text."""
    for path in documents():
        if path.name.removesuffix(".lumi.json") in without:
            continue
        try:
            yield path.name.removesuffix(".lumi.json"), minified(unspaced(json.loads(substituted(path.read_text(encoding="utf-8")))))
        except ValueError as error:
            raise OSError(f"{path.relative_to(ROOT)} is not JSON: {error}") from None


def bundle(without=()) -> bytes:
    return pack([Entry(name, "document", text, "deflate4k") for name, text in texts(without) if name not in PLAIN])


def string_literal(text: bytes) -> str:
    """`text` as a C string literal: printable ASCII as itself, quote and backslash escaped, `?` (a trigraph's start)
    and every other byte in octal."""
    def char(byte):
        if byte in b'"\\':
            return "\\" + chr(byte)
        return chr(byte) if 32 <= byte < 127 and byte != ord("?") else f"\\{byte:03o}"
    return '"' + "".join(map(char, text)) + '"'


def plain() -> str:
    """builtin_plain.inc: one `{name, text}` row per PLAIN document."""
    return "".join(f'{{"{name}", {string_literal(text)}}},\n' for name, text in texts() if name in PLAIN)


def generate(directory, without=()) -> None:
    unknown = set(without) - {path.name.removesuffix(".lumi.json") for path in documents()}
    if unknown:
        raise OSError(f"--without names no screen: {', '.join(sorted(unknown))}")
    data, rows = bundle(without), plain()
    lines = (", ".join(str(byte) for byte in data[start:start + 24]) for start in range(0, len(data), 24))
    Path(directory).mkdir(parents=True, exist_ok=True)
    (Path(directory) / OUT).write_text(",\n".join(lines) + "\n")
    (Path(directory) / PLAIN_OUT).write_text(rows)


def cached():
    digest = hashlib.sha256()
    headers = (HERE.parent / header for header, _ in MACROS.values())
    for path in (Path(__file__).resolve(), ROOT / "tools" / "lumilangpack" / "lumibundle.py", *headers, *documents()):
        digest.update(path.read_bytes())
    return fetchdep.cached(f"screenpack-{digest.hexdigest()[:12]}", generate)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("directory", nargs="?", help=f"write {OUT} and {PLAIN_OUT} here")
    parser.add_argument("--cached", action="store_true", help="print a cached directory holding them")
    parser.add_argument("--without", action="append", default=[], metavar="NAME", help="leave this screen out")
    args = parser.parse_args(argv)
    if not args.cached and not args.directory:
        parser.error("name a directory, or --cached")
    try:
        print(cached()) if args.cached else generate(args.directory, args.without)
    except (fetchdep.FetchError, OSError) as error:
        print(f"screenpack: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
