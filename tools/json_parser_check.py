#!/usr/bin/env python3
"""The panel and its plugins read JSON with json_stream, never cJSON (PLG-133).

    python3 tools/json_parser_check.py check      fail on cJSON.h included, espressif/cjson or IDF's `json` required
                                                 under panel/ or plugin/, outside the files ALLOWED names
    python3 tools/json_parser_check.py selftest   check fails on a planted include, manifest line, REQUIRES and `uses`

LumiLang's document parser (lumilang/engine/luminode.c) is not looked at; it shares LwJSON with json_stream.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TREES = ("panel/", "plugin/")

# Host-only test code may use cJSON, each file for its reason.
ALLOWED = {
    "panel/test/test_luminode.c": "host test: cJSON is the oracle luminode's parse is compared against",
    "plugin/host/os/host_scenario.c": "host harness: reads scenario files, never in an image",
    "plugin/test/test_http_relay.c": "host test: checks the relay's frames with an independent parser",
}

INCLUDE = re.compile(r'^\s*#\s*include\s*[<"](?:[\w./-]*/)?(cJSON(?:_Utils)?\.h)[>"]', re.MULTILINE)
MANIFEST = re.compile(r"^\s*espressif/cjson\s*:", re.MULTILINE)
REQUIRES = re.compile(r"\b(?:PRIV_)?REQUIRES\b([^)]*)", re.DOTALL)
USES = re.compile(r'"header"\s*:\s*"cJSON\.h"')
SOURCE_SUFFIXES = (".c", ".h", ".inc", ".cpp", ".hpp")


def findings_in(path, text):
    """Why `path` with `text` brings cJSON in; empty when it does not."""
    found = []
    if path.endswith(SOURCE_SUFFIXES):
        found += [f"includes {header}" for header in INCLUDE.findall(text)]
    elif path.endswith("idf_component.yml") and MANIFEST.search(text):
        found.append("names espressif/cjson")
    elif path.endswith(("CMakeLists.txt", ".cmake")):
        code = "\n".join(line.split("#", 1)[0] for line in text.splitlines())
        for words in REQUIRES.findall(code):
            if {"json", "espressif__cjson"} & set(words.split()):
                found.append("requires cJSON (`json` or espressif__cjson)")
    elif path.endswith("plugin.json") and USES.search(text):
        found.append("declares cJSON.h in `uses`")
    return found


def problems(files, allowed=ALLOWED):
    """Findings over {path: text}: a use outside `allowed`, and an allowance no file needs any more."""
    out = []
    using = set()
    for path, text in sorted(files.items()):
        found = findings_in(path, text)
        if found:
            using.add(path)
        if found and path not in allowed:
            out += [f"{path}: {reason}; read JSON with json_stream (panel/components/json_stream, PLG-133)"
                    for reason in found]
    out += [f"{path}: allowed to use cJSON and no longer does; drop it from ALLOWED" for path in sorted(set(allowed) - using)
            if path in files]
    out += [f"{path}: allowed to use cJSON and does not exist; drop it from ALLOWED" for path in sorted(allowed)
            if path not in files]
    return out


def tracked():
    """{path: text} of every tracked file under TREES that could bring cJSON in."""
    listed = subprocess.run(["git", "-C", str(ROOT), "ls-files", "--", *TREES], capture_output=True, text=True, check=True)
    wanted = SOURCE_SUFFIXES + ("idf_component.yml", "CMakeLists.txt", ".cmake", "plugin.json")
    files = {}
    for path in listed.stdout.splitlines():
        if path.endswith(wanted) and (ROOT / path).is_file():
            files[path] = (ROOT / path).read_text(errors="replace")
    return files


def check():
    files = tracked()
    if len(files) < 100:
        print(f"json_parser_check: read only {len(files)} files under {', '.join(TREES)}; the scan did not run")
        return 1
    found = problems(files)
    for line in found:
        print(f"json_parser_check: {line}")
    print(f"json_parser_check: {'FAIL' if found else 'ok'} ({len(files)} files)")
    return 1 if found else 0


def selftest():
    clean = {"panel/main/a.c": '#include "json_stream.h"\n', "panel/test/test_luminode.c": '#include "cJSON.h"\n'}
    allowed = {"panel/test/test_luminode.c": "oracle"}
    planted = {
        "an include": {"panel/main/b.c": '#include "cJSON.h"\n'},
        "an include with spaces": {"plugin/plugins/x/x.h": '#  include <cJSON.h>\n'},
        "an include through a directory": {"panel/main/c.c": '#include <cjson/cJSON.h>\n'},
        "a manifest line": {"plugin/plugins/x/idf_component.yml": 'dependencies:\n  espressif/cjson: "^1.7.19"\n'},
        "a REQUIRES": {"plugin/plugins/x/CMakeLists.txt": "idf_component_register(SRCS x.c\n  REQUIRES plug json)\n"},
        "a `uses`": {"plugin/plugins/x/plugin.json": '{"uses": [{"header": "cJSON.h", "why": "x"}]}'},
        "a stale allowance": {"panel/test/test_luminode.c": "int main(void) { return 0; }\n"},
    }
    failures = []
    if problems(clean, allowed):
        failures.append(f"a clean tree fails: {problems(clean, allowed)}")
    if problems({**clean, "plugin/x/CMakeLists.txt": "# REQUIRES json, said in a comment\n"}, allowed):
        failures.append("a comment naming `json` fails")
    for what, files in planted.items():
        if not problems({**clean, **files}, allowed):
            failures.append(f"{what} passes")
    for line in failures:
        print(f"json_parser_check selftest: {line}")
    print(f"json_parser_check selftest: {'FAIL' if failures else 'ok'} ({len(planted)} plantings)")
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=["check", "selftest"])
    arguments = parser.parse_args()
    return check() if arguments.command == "check" else selftest()


if __name__ == "__main__":
    sys.exit(main())
