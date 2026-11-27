#!/usr/bin/env python3
"""Show the plugin manager's host test failing when a store-install guard of plugin_manager.c is removed.

    python3 plugin/test/redcheck_store_install.py

Each mutant breaks one guard of plugin/plugins/plugin-manager/plugin_manager.c, runs
`harness.py test plugin-manager` and expects it red; the file is restored after every run, even on Ctrl-C.
A mutant the test does not see prints NOT RED, one that does not build BROKEN MUTATION; either exits non-zero,
as does a test that is not green on the unbroken file. Not for CI: it rewrites a tracked file while it runs. @req PLG-107
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "plugin" / "plugins" / "plugin-manager" / "plugin_manager.c"
TEST = [sys.executable, str(ROOT / "plugin" / "host" / "harness.py"), "test", "plugin-manager"]

# (guard, text that occurs once, what replaces it)
MUTANTS = [
    ("an app for another chip is not offered", "if (!reader->for_chip) {", "if (0) {"),
    ("an app needing a capability this panel lacks is not offered", "if (!cap_plugins_can_install(reader->row.caps)) {", "if (0) {"),
    ("an address outside the origin is refused",
     "relative[0] == '/' || strstr(relative, \"://\") || strstr(relative, \"..\")", "0"),
    ("rows past what the screen holds are counted", "reader->beyond++;", "(void) 0;"),
    ("a list that is not whole JSON is refused",
     "bool whole = reader->found || (!reader->misplaced && json_stream_end(reader->json));", "bool whole = !reader->misplaced;"),
    ("a member twice in one row refuses the list", "(path < FIELD_TARGET && (reader->seen & (1u << path)))", "0"),
    ("a failed fetch keeps none of the rows it read", "job->app_count = 0;", "(void) 0;"),
    ("a row split across fetch chunks is read on",
     "return json_stream_feed(reader->json, data, length) && !reader->found && !reader->misplaced;",
     "return json_stream_feed(reader->json, data, length) && false;"),
    ("an image that runs no app fetches nothing more", "if (!cap_plugins_can_install(NULL)) {", "if (0) {"),
    ("the installer gets the store's sha256", "app->file.bytes, app->file.sha256,", "app->file.bytes, app->version,"),
    ("the installer gets the store's byte count", "app->file.url, app->file.bytes,", "app->file.url, app->file.bytes + 1,"),
    ("a tap on an unlisted app starts nothing", "    if (!is_listed_app(id)) {\n        return;", "    if (0) {\n        return;"),
    ("Remove only touches a listed app", "if (!is_listed_app(id) || s_installing[0]) {", "if (s_installing[0]) {"),
    ("one install at a time", "if (s_installing[0] || plug_working()) {", "if (0) {"),
    ("the tap checks the entry again", "reader->refused = refused;", "reader->refused = NULL;"),
]


def run_test():
    return subprocess.run(TEST, capture_output=True, text=True, cwd=ROOT)


def main():
    if len(sys.argv) > 1:
        print(__doc__)
        return 0 if sys.argv[1] in ("-h", "--help") else 2
    original = SOURCE.read_text()
    failures = 0
    base = run_test()
    print(f"unbroken file: {'green' if base.returncode == 0 else 'RED'}")
    if base.returncode != 0:
        print(base.stdout[-1500:], base.stderr[-1500:])
        return 1
    try:
        for guard, old, new in MUTANTS:
            if original.count(old) != 1:
                print(f"BROKEN MUTATION  {guard}: the text occurs {original.count(old)} times")
                failures += 1
                continue
            SOURCE.write_text(original.replace(old, new))
            result = run_test()
            output = result.stdout + result.stderr
            if result.returncode == 0:
                verdict = "NOT RED"
            elif "error:" in output and "FAIL" not in output:
                verdict = "BROKEN MUTATION"
            else:
                verdict = "RED"
            failures += verdict != "RED"
            print(f"{verdict:16} {guard}")
    finally:
        SOURCE.write_text(original)
    print(f"{len(MUTANTS) - failures} of {len(MUTANTS)} guards caught")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
