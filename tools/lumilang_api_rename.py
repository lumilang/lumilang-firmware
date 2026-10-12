#!/usr/bin/env python3
"""lumilang_api_rename - rewrite C sources from the LumiLang engine's old entry-point names to the integration API's.

    python3 tools/lumilang_api_rename.py FILE...        rewrite in place; prints each file changed
    python3 tools/lumilang_api_rename.py --check FILE...  exit 1 when a file still uses an old name

For a branch written against the names before lumilang/include/lumilang.h (FMT-12): run it over the branch's
changed .c/.h files, then fix what the compiler still names (the display setters became lumilang_set_screen()).
@req FMT-12
"""
import argparse
import re
import sys
from pathlib import Path

RENAMES = {
    "lumilang_render": "lumilang_load",
    "lumilang_render_into": "lumilang_load_into",
    "lumilang_render_doc": "lumilang_load_parsed",
    "lumilang_render_into_doc": "lumilang_load_parsed_into",
    "lumilang_patch_state": "lumilang_patch",
    "lumilang_global_set_num": "lumilang_value_set_number",
    "lumilang_global_set_str": "lumilang_value_set_string",
    "lumilang_global_clear": "lumilang_value_clear",
    "lumilang_global_apply": "lumilang_values_apply",
    "lumilang_global_wanted": "lumilang_value_wanted",
    "lumilang_global_on_want": "lumilang_values_on_want",
    "lumilang_global_set_json": "lumilang_values_set_json",
    "lumilang_global_debug": "lumilang_values_debug",
}
OLD = re.compile(r"\b(" + "|".join(sorted(RENAMES, key=len, reverse=True)) + r")\b")


def rewrite(text):
    return OLD.sub(lambda m: RENAMES[m.group(1)], text)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    stale = 0
    for path in args.files:
        text = path.read_text()
        new = rewrite(text)
        if new == text:
            continue
        if args.check:
            stale += 1
            print(f"{path}: {', '.join(sorted(set(OLD.findall(text))))}")
        else:
            path.write_text(new)
            print(path)
    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main())
