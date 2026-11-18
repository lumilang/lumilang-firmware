#!/usr/bin/env python3
"""Build luminode.c with a sanitizer and check that it reads the quirk corpus as the byte-at-a-time reader it replaced did.

    python3 panel/test/test_luminode_quirks.py             check against panel/test/luminode_quirks.golden
    python3 panel/test/test_luminode_quirks.py --record    write the golden from this build (only from a reader known to be right;
                                                        -IDIR adds an include path, for a reader that includes LwJSON)

luminode_quirks_gen.py writes 6,179 documents that probe the reader's edges (strings and numbers across the 128-byte part
size and the 65,535-byte pool limit, the nesting stack, form feeds, newlines and escapes inside strings, stray bytes after
the root); luminode_quirks_main.c reads each in sixteen modes and prints one line per fifty documents: how many were
accepted and a digest of every outcome (error, line, column, offset and the whole tree). The golden lines were recorded
from LwJSON's stream parser, which luminode.c read documents with until its own tokenizer replaced it (route/parse2 of the
lv_obj removal ran both over the corpus, 21.6 million enumerated short strings and 226,000 mutants: no difference).
@req SEC-7
"""
import subprocess
import sys
import tempfile
from pathlib import Path

import test_luminode as base   # panel/test is on the path when this runs as a script: its sources, includes and compiler

HERE = base.HERE
SOURCES = [HERE / "luminode_quirks_main.c", *base.LUMINODE_SOURCES[:1], *base.LUMINODE_SOURCES[2:]]   # luminode.c and its tables, not the merge
GOLDEN = HERE / "luminode_quirks.golden"


def main():
    record = "--record" in sys.argv
    extra = [f"-I{a[2:]}" for a in sys.argv if a.startswith("-I")]   # -IDIR: where a reader that still includes LwJSON finds it
    with tempfile.TemporaryDirectory(prefix="luminode-quirks-") as tmp:
        tmp = Path(tmp)
        binary = tmp / "luminode_quirks"
        built = subprocess.run([base.harness.CC, "-Os", "-std=gnu17", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                                "-fno-omit-frame-pointer", *[f"-I{i}" for i in base.INCLUDES], *extra, *map(str, SOURCES), "-o", str(binary), "-lm"],
                               capture_output=True, text=True)
        if built.returncode:
            sys.exit(f"build failed:\n{built.stderr[-1500:]}")
        docs = tmp / "docs"
        subprocess.run([sys.executable, str(HERE / "luminode_quirks_gen.py"), str(docs)], check=True, capture_output=True)
        ran = subprocess.run([str(binary), str(docs)], capture_output=True, text=True,
                             env={"ASAN_OPTIONS": "detect_leaks=1", "UBSAN_OPTIONS": "print_stacktrace=1"})
        if ran.returncode:
            sys.exit(f"the quirk run failed ({ran.returncode}):\n{ran.stderr[-1500:]}")
    if record:
        GOLDEN.write_text(ran.stdout)
        print(f"recorded {len(ran.stdout.splitlines())} lines to {GOLDEN}")
        return 0
    want, got = GOLDEN.read_text().splitlines(), ran.stdout.splitlines()
    bad = [(a, b) for a, b in zip(want, got) if a != b]
    if bad or len(want) != len(got):
        for a, b in bad[:10]:
            print(f"golden {a}\nbuild  {b}")
        sys.exit(f"the reader differs from the recorded one in {len(bad)} of {len(want)} groups of fifty documents (lengths {len(want)}, {len(got)})")
    print(f"luminode quirks: {len(got)} groups of fifty documents, all as recorded")
    return 0


if __name__ == "__main__":
    sys.exit(main())
