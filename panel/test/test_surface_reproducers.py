#!/usr/bin/env python3
"""Build and run each reproducer of a mitigated risk surface under ASan and UBSan: a use of released memory must stay gone.

    python3 panel/test/test_surface_reproducers.py            every docs/security/repros/*/cases.txt line
    python3 panel/test/test_surface_reproducers.py --help     this text

A line of cases.txt is a program in its folder and the way it is run (its first argument); a `-I<path>` word adds that
repository directory to the program's include path. Each is built on the records
build (`lumilang_cc.run`); a sanitizer report or a non-zero exit fails it. Each case aborted on the audited commit b9dc345.

@req SEC-29
"""
import sys
from pathlib import Path

from lumilang_cc import run

REPOSITORY = Path(__file__).resolve().parent.parent.parent
REPRODUCER_FOLDERS = REPOSITORY / "docs" / "security" / "repros"
SANITIZER_FLAGS = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-O0", "-g"]
# malloc_fill_byte=1: a field nothing wrote reads as a small number a document can hold, as test_lumilang_lifetime.py has it
ENVIRONMENT = {"ASAN_OPTIONS": "detect_leaks=0:malloc_fill_byte=1:max_malloc_fill_size=65536"}


def cases():
    """(folder, program, include flags, arguments) for every line of every cases.txt."""
    for listing in sorted(REPRODUCER_FOLDERS.glob("*/cases.txt")):
        for line in listing.read_text().splitlines():
            if line.strip() and not line.startswith("#"):
                program, *words = line.split()
                includes = [f"-I{REPOSITORY / word[2:]}" for word in words if word.startswith("-I")]
                yield listing.parent, program, includes, [word for word in words if not word.startswith("-I")]


if __name__ == "__main__":
    if "-h" in sys.argv or "--help" in sys.argv:
        print(__doc__)
        sys.exit(0)
    failed = 0
    count = 0
    for folder, program, includes, arguments in cases():
        count += 1
        code = run("surface_repro", __doc__, env=ENVIRONMENT, cflags=[*SANITIZER_FLAGS, *includes], records=True,
                   source=str(folder / program), arguments=arguments)
        print(f"{'ok  ' if code == 0 else 'FAIL'} {folder.name}/{program} {' '.join(arguments)}", flush=True)
        failed += code != 0
    if not count:
        print("no case found under docs/security/repros: a check that ran nothing fails")
    sys.exit(1 if failed or not count else 0)
