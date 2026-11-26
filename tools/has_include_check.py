#!/usr/bin/env python3
"""has_include_check - our own C and C++ never probe a header with __has_include.

    has_include_check check      the tracked tree
    has_include_check selftest   scratch repositories with a planted probe, each case judged

Why: the labs and CI share one ccache in direct mode (PLAB-3), which keys an object on the headers its compile found.
A header a `__has_include` looked for and did not find is in no such list, so once it appears direct mode hands back
the object compiled without it: proven on esp32s3 gcc in display-fleet#4629, and met by the October 2026 QEMU bench
in ~/research/dblfloat-2026-10-06/bench/ (ttbench.c's ttprobe.h).

Say instead what the probe guessed: ESP_PLATFORM for chip against host, a CONFIG_* from sdkconfig.h through the normal
include, or a -D the build passes (harness.py fake_flags(), the lumilang component's CONFIG_PAINT_METER). A regenerated
LVGLImage.py table (panel/main/images/lumilang_img_*.c) brings LVGL's probe back: cut it to `#include "lvgl.h"`.

Vendor code keeps its probes: managed_components/, fetched trees (never tracked), and the directories
tools/vendorcheck.py names are not scanned; tools/ccache_namespace.cmake gives every vendor version its own namespace.

An entry in tools/has-include-allowlist.yml (`path`, `reason`) excuses one tracked file. It is acceptable only where no
build input can say the same and the header can never appear after a first compile; the reason says why. An entry
without a reason, or for a file that no longer probes, is a finding.

Exit 0 clean, 1 findings, 2 could not ask (no git, unreadable allowlist).

@req CI-56
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from vendorcheck import VENDOR_DIRS  # noqa: E402

ALLOWLIST = "tools/has-include-allowlist.yml"
SOURCES = ["*.c", "*.h", "*.inc", "*.cc", "*.cpp", "*.cxx", "*.hpp", "*.hh", "*.ipp"]
VENDOR = VENDOR_DIRS | {"managed_components"}
DIRECTIVE = re.compile(r"\s*#.*\b__has_include(_next)?\b")


class CannotAsk(Exception):
    pass


def git_paths(root, *args):
    result = subprocess.run(["git", *args], cwd=root, capture_output=True, text=True)
    if result.returncode not in (0, 1):   # git grep: 1 is no match
        raise CannotAsk(f"git {args[0]}: {result.stderr.strip()}")
    return [path for path in result.stdout.split("\0") if path]


def probing_lines(text):
    """Line numbers of the preprocessor lines that name __has_include, a continued line counted where it starts."""
    lines, logical, first = [], "", None
    for number, line in enumerate(text.splitlines(), 1):
        first = first or number
        if line.endswith("\\"):
            logical += line[:-1]
            continue
        if DIRECTIVE.match(logical + line):
            lines.append(first)
        logical, first = "", None
    return lines


def allowlist(root):
    path = root / ALLOWLIST
    try:
        entries = (yaml.safe_load(path.read_text()) or {}).get("allow") if path.exists() else []
    except (yaml.YAMLError, AttributeError) as error:
        raise CannotAsk(f"{ALLOWLIST}: {error}") from None
    entries = entries or []
    if not isinstance(entries, list) or not all(isinstance(entry, dict) for entry in entries):
        raise CannotAsk(f"{ALLOWLIST}: `allow` must be a list of {{path, reason}} mappings")
    return entries


def findings(root):
    out, allowed = [], set()
    candidates = git_paths(root, "grep", "-z", "-l", "-I", "__has_include", "--", *SOURCES)
    probes = {}
    for path in candidates:
        if VENDOR.intersection(part.lower() for part in path.split("/")[:-1]):
            continue
        lines = probing_lines((root / path).read_text(errors="replace"))
        if lines:
            probes[path] = lines
    for entry in allowlist(root):
        path, reason = str(entry.get("path", "")), str(entry.get("reason", "")).strip()
        if not path or not reason:
            out.append(f"{ALLOWLIST}: an entry needs `path` and `reason`: {entry!r}")
            continue
        allowed.add(path)
        if path not in probes:
            out.append(f"{ALLOWLIST}: {path}: probes no header any more - remove the entry")
    for path, lines in sorted(probes.items()):
        if path not in allowed:
            out += [f"{path}:{line}: __has_include in our own code" for line in lines]
    return out


def run_check(_arguments):
    try:
        out = findings(ROOT)
    except CannotAsk as error:
        print(f"has_include_check: {error}", file=sys.stderr)
        return 2
    for line in out:
        print(line)
    if out:
        print(f"\n{len(out)} finding(s). ccache's direct mode returns a stale object once a probed header appears; "
              "use ESP_PLATFORM, a CONFIG_* or a -D from the build (tools/has_include_check.py's header).")
        return 1
    print("ok - our own code probes no header with __has_include")
    return 0


PROBE = '#if __has_include("x.h")\n#include "x.h"\n#endif\n'
ALLOW = "allow:\n  - path: src/a.c\n    reason: {}\n"
CASES = [  # (what, files, expected: "clean" | "finding" | "cannot ask")
    ("a tree with no probe", {"src/a.c": "int a;\n"}, "clean"),
    ("a planted probe", {"src/a.c": PROBE}, "finding"),
    ("a probe on a continued line", {"src/a.h": "#if defined(A) && \\\n    __has_include(<b.h>)\n#endif\n"}, "finding"),
    ("#ifdef __has_include", {"src/a.inc": "#ifdef __has_include\n#endif\n"}, "finding"),
    ("__has_include_next", {"src/a.cpp": "#if __has_include_next(<c.h>)\n#endif\n"}, "finding"),
    ("a comment naming it", {"src/a.c": "/* never __has_include here */\nint a;\n"}, "clean"),
    ("a vendor tree", {"x/third_party/lib/l.c": PROBE, "managed_components/lvgl/l.h": PROBE}, "clean"),
    ("an allowlisted file with a reason", {"src/a.c": PROBE, ALLOWLIST: ALLOW.format("x.h is written before cmake runs")},
     "clean"),
    ("an allowlist entry with no reason", {"src/a.c": PROBE, ALLOWLIST: ALLOW.format('""')}, "finding"),
    ("an allowlist entry whose file probes no more", {"src/a.c": "int a;\n", ALLOWLIST: ALLOW.format("gone")}, "finding"),
    ("an allowlist entry that is a bare string", {ALLOWLIST: 'allow:\n  - "src/a.c"\n'}, "cannot ask"),
]


def run_selftest(_arguments):
    wrong = 0
    for what, files, want in CASES:
        with tempfile.TemporaryDirectory(prefix="has_include_check-") as scratch:
            root = Path(scratch)
            subprocess.run(["git", "init", "-q"], cwd=root, check=True)
            for relative, text in files.items():
                (root / relative).parent.mkdir(parents=True, exist_ok=True)
                (root / relative).write_text(text)
            subprocess.run(["git", "add", "-A"], cwd=root, check=True)
            try:
                got = "finding" if findings(root) else "clean"
            except CannotAsk:
                got = "cannot ask"
        wrong += got != want
        print(f"  {'ok    ' if got == want else 'FAILED'} {want}: {what}")
    print(f"\n{'ok' if not wrong else 'FAILED'} -- {len(CASES)} cases, {wrong} wrong")
    return 1 if wrong else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check", help="the tracked tree against CI-56").set_defaults(run=run_check)
    commands.add_parser("selftest", help="show each case judged").set_defaults(run=run_selftest)
    arguments = parser.parse_args()
    return arguments.run(arguments)


if __name__ == "__main__":
    sys.exit(main())
