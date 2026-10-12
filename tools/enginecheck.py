#!/usr/bin/env python3
"""enginecheck - the LumiLang engine builds with no platform or panel header on its include path (gate A).

    python3 tools/enginecheck.py check      scan and compile; exit 1 on anything new
    python3 tools/enginecheck.py selftest   the scan refuses what it is meant to

Gate A: every lumilang/engine source compiles (-fsyntax-only) with lumilang/include, lumilang/engine, LVGL and LwJSON
alone on its include path, and no engine or lumilang/include file names ESP_PLATFORM or includes an esp_*,
freertos/ or zephyr/ header. A header the engine still takes from elsewhere is a line of ALLOWED, copied
alone into a scratch directory for the compile; the list may only shrink.

Gate B: the integration's own code (panel/main, plugin/plugins, plugin/caps, android/native, tests excepted) includes
no engine header that lumilang/include does not publish, and never lumilang_debug.h, the test and tool seams.

@req FMT-12
"""
import argparse
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ENGINE = ROOT / "lumilang" / "engine"
INCLUDE = ROOT / "lumilang" / "include"
sys.path.insert(0, str(ROOT / "plugin" / "host"))

# (engine file, header it includes from outside the engine, where that header is), copied alone onto the compile's
# include path; the route out of each is the public API's own header, so the list only shrinks.
ALLOWED = []
PLATFORM_INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]((?:esp_|freertos/|zephyr/)[^>"]*)[>"]', re.M)
PLATFORM_MACRO = re.compile(r"\bESP_PLATFORM\b")
LOCAL_INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
INTEGRATION = ("panel/main", "plugin/plugins", "plugin/caps", "android/native")
NOT_INTEGRATION = re.compile(r"(^|/)(test_[^/]*|[^/]*_selftest\.c|[^/]*_test\.c)$")
# (integration file, engine header): gate B's allowlist, which only shrinks.
ALLOWED_B = []


def integration_files():
    return sorted(p for d in INTEGRATION for p in (ROOT / d).rglob("*")
                  if p.suffix in (".c", ".h") and p.is_file() and not NOT_INTEGRATION.search(str(p.relative_to(ROOT))))


def gate_b(files):
    """Each include of an engine-only header, or of lumilang_debug.h, from the integration's own code."""
    private = {p.name for p in ENGINE.rglob("*") if p.suffix in (".h", ".inc")} - {p.name for p in INCLUDE.glob("*.h")}
    private |= {"lumilang_debug.h", "lumilang_internal.h"}
    found = []
    for path in files:
        rel = str(path.relative_to(ROOT))
        for name in LOCAL_INCLUDE.findall(path.read_text(errors="replace")):
            if (Path(name).name in private or name.startswith(("theme/", "generated/"))) and (rel, name) not in ALLOWED_B:
                found.append(f"{rel}: includes {name}, which lumilang/include does not publish to an integration")
    return found


def engine_files():
    return sorted(p for d in (ENGINE, INCLUDE) for p in d.rglob("*")
                  if p.suffix in (".c", ".h", ".inc") and p.is_file())


def scan(files):
    """Each platform include or ESP_PLATFORM in `files`, as `path:line: what`."""
    found = []
    for path in files:
        text = path.read_text(errors="replace")
        for pattern, what in ((PLATFORM_INCLUDE, "includes a platform header"), (PLATFORM_MACRO, "names ESP_PLATFORM")):
            for match in pattern.finditer(text):
                line = text.count("\n", 0, match.start()) + 1
                found.append(f"{path.relative_to(ROOT)}:{line}: {what} ({match.group(0).strip()})")
    return found


def copy_with_includes(header, scratch):
    """`header` and the quoted includes it finds beside itself, transitively, into `scratch`."""
    todo = [header]
    while todo:
        path = todo.pop()
        target = scratch / path.name
        if target.exists():
            continue
        text = path.read_text()
        target.write_text(text)
        todo += [path.parent / n for n in LOCAL_INCLUDE.findall(text) if (path.parent / n).exists()]


def compile_sources(allowed_dir):
    import harness
    listing = (ENGINE / "sources.cmake").read_text()
    names = re.findall(r'"([^"]+\.c)"', listing)
    flags = ["-std=gnu17", "-fsyntax-only", "-w",
             f"-I{INCLUDE}", f"-I{ENGINE / 'generated'}", f"-I{ENGINE}", f"-I{harness.lwjson_dir()}", f"-I{allowed_dir}", *harness.lv_flags()]

    units = [ENGINE / n for n in names] + sorted(INCLUDE.glob("*.h"))   # a public header compiles on its own too

    def one(unit):
        result = subprocess.run([harness.CC, *flags, "-x", "c", str(unit)], capture_output=True, text=True)
        return str(unit.relative_to(ROOT)), result.returncode, result.stderr

    with ThreadPoolExecutor() as pool:
        return [r for r in pool.map(one, units) if r[1]], len(units)


def check(_args):
    files = engine_files()
    problems = scan(files)
    text = "".join(p.read_text(errors="replace") for p in files)
    integration = integration_files()
    problems += gate_b(integration)
    integration_text = {str(p.relative_to(ROOT)): p.read_text(errors="replace") for p in integration}
    problems += [f"ALLOWED_B names {f} -> {h}, which no longer includes it: delete the line"
                 for f, h in ALLOWED_B if f'#include "{h}"' not in integration_text.get(f, "")]
    problems += [f"ALLOWED names {f} -> {h}, which the engine no longer includes: delete the line"
                 for f, h, _ in ALLOWED if f'#include "{h}"' not in text]
    with tempfile.TemporaryDirectory() as scratch:
        for *_, path in ALLOWED:
            copy_with_includes(ROOT / path, Path(scratch))
        failed, count = compile_sources(scratch)
    for name, _, stderr in failed:
        problems.append(f"{name} does not compile on the engine's include path alone:\n{stderr.strip()}")
    for p in problems:
        print(p)
    print(f"enginecheck: {len(files)} engine files scanned, {count - len(failed)} of {count} sources and public headers "
          f"compiled alone, {len(ALLOWED)} allowed outside header(s); {len(integration)} integration files, "
          f"{len(ALLOWED_B)} allowed engine include(s); {len(problems)} problem(s)")
    return 1 if problems else 0


def selftest(_args):
    with tempfile.TemporaryDirectory() as scratch:
        bad = Path(scratch) / "bad.c"
        bad.write_text('#include "esp_heap_caps.h"\n#include <freertos/task.h>\n#if ESP_PLATFORM\n#endif\n')
        good = Path(scratch) / "good.c"
        good.write_text('#include "lvgl.h"\n/* esp_ in a comment */\n')
        global ROOT
        saved, ROOT = ROOT, Path(scratch)
        try:
            found_bad, found_good = scan([bad]), scan([good])
        finally:
            ROOT = saved
    ok = len(found_bad) == 3 and not found_good
    print(f"enginecheck selftest: {'ok' if ok else 'FAILED'} ({len(found_bad)} of 3 refused, {len(found_good)} false)")
    return 0 if ok else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("check").set_defaults(run=check)
    sub.add_parser("selftest").set_defaults(run=selftest)
    args = parser.parse_args()
    return args.run(args)


if __name__ == "__main__":
    sys.exit(main())
