#!/usr/bin/env python3
"""sizeadvisory - run a size check whose per-figure baseline findings only warn, while its other rules still fail. @req CAP-9

    python3 tools/sizeadvisory.py -- python3 tools/lumilangcensus.py check --built FILE ...
    python3 tools/sizeadvisory.py selftest

The per-file size baselines (imagebudget, lvglcensus, lumilangcensus, firmwarecensus, lumilangobjects, the lvglcmp ratchet) are
advisory until the size report comment replaces them (QUALITY-GATES.md, CAP-9): a figure past its baseline, one with no
baseline, a raise without its record or its `Budget:` line is printed as it always was, as a `::warning::` and in the step
summary, and passes. Everything else a check refuses stays red: a debug part linked in an image, a module listed dead or
refused, an image over its slot, framebuffers that differ, a tool that broke (any exit but 0 and 1), and an exit 1 that no
advisory finding explains. The owner's flash rule (code plus rodata over about 256 B on a chip needs `flash-go`) is
prgate's `measured flash` row and is untouched.
"""
import os
import re
import subprocess
import sys

# A baseline finding: the byte ratchets' own words (tools/imagebudget.py, lvglcensus.py, lumilangcensus.py, lumilangobjects.py,
# panel/test/lvglcmp/suite.py). Anything not matched here keeps its `::error::` and its failure.
ADVISORY = re.compile(r" grew [+-]\d+ B to \d+ and its baseline holds \d+| \d+ has no baseline: record it"
                      r"| raised [+-]\d+ B(:| past its \d+ B line)| is in the baseline and no longer measured"
                      r"|^FAIL \d+ LumiLang object figure|^::error::lvglcmp (regressed|no longer measured):")
ERROR = "::error::"


def rewrite(line):
    """(the line as printed, advisory finding?, hard error?)."""
    if ADVISORY.search(line):
        return "::warning::" + line.removeprefix(ERROR), True, False
    return line, False, line.startswith(ERROR)


def verdict(code, advisory, hard):
    """The step's exit code: a finding only warns; a hard error, a broken tool or an unexplained exit 1 fails."""
    if code not in (0, 1):
        return code
    if hard or (code == 1 and not advisory):
        return 1
    return 0


def run(command, out=sys.stdout):
    advisory = hard = 0
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace") as child:
        for line in child.stdout:
            shown, is_advisory, is_hard = rewrite(line.rstrip("\n"))
            advisory += is_advisory
            hard += is_hard
            print(shown, file=out, flush=True)
    code = verdict(child.returncode, advisory, hard)
    if advisory:
        note = (f"{advisory} size baseline finding(s) from `{' '.join(command[:2])}`: advisory until the size report replaces "
                "the per-file baselines (CAP-9); nothing to record")
        print(f"::warning::{note}", file=out)
        if os.environ.get("GITHUB_STEP_SUMMARY"):
            with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as summary:
                summary.write(f"### Size baselines: advisory\n\n{note}\n\n")
    return code


def selftest():
    cases = [
        ("a grown part only warns", rewrite("::error::esp32s3/lumilang.c grew +4 B to 22899 and its baseline holds 22895: x"),
         ("::warning::esp32s3/lumilang.c grew +4 B to 22899 and its baseline holds 22895: x", True, False)),
        ("a raise past its line only warns", rewrite("::error::esp32s3/total raised +300 B past its 256 B line: y")[1], True),
        ("lumilangobjects' line only warns", rewrite("FAIL 2 LumiLang object figure(s) rose past 256 B")[1], True),
        ("an lvglcmp regression only warns", rewrite("::error::lvglcmp regressed: a/b/bytes: 1 -> 2")[1], True),
        ("differing framebuffers stay red", rewrite("::error::lvglcmp framebuffers differ: s1"), ("::error::lvglcmp framebuffers differ: s1", False, True)),
        ("a debug part stays red", rewrite("::error::esp32s3/lumilang_dump.c links 768 B of debug code: build it out")[2], True),
        ("an image over its slot stays red", rewrite("::error::esp32s3/image_bytes 9 is over its budget 8 (slot less 65536): shrink")[2], True),
        ("findings alone pass", verdict(1, 3, 0), 0),
        ("a hard error fails beside findings", verdict(1, 3, 1), 1),
        ("an unexplained exit 1 fails", verdict(1, 0, 0), 1),
        ("a broken tool fails", verdict(2, 3, 0), 2),
        ("a clean run passes", verdict(0, 0, 0), 0),
    ]
    bad = [name for name, got, want in cases if got != want]
    for name in bad:
        print(f"BAD {name}")
    print(f"sizeadvisory selftest: {len(cases) - len(bad)}/{len(cases)} ok")
    return 1 if bad else 0


def main(argv):
    if argv == ["selftest"]:
        return selftest()
    if not argv or argv[0] != "--" or len(argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    return run(argv[1:])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
