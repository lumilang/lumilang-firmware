#!/usr/bin/env python3
"""Build and run test_hex_text.c, then show the compile-time guard of HEX_ENCODE can fail.

    python3 panel/test/test_hex_text.py [--help]

Exits non-zero on a failed check, or when a call the macro must refuse compiles.
@req PLG-170
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent / "components" / "hex_text"
HEADER = '#include "hex_text.h"\n'
# Each body must fail to compile: an array too small, a pointer, and a count one past what fits.
REFUSED = [
    ("a buffer one byte short", "uint8_t b[4]; char o[8]; void f(void) { HEX_ENCODE(b, sizeof b, o); }"),
    ("a pointer for the buffer", "uint8_t b[4]; char o[64]; char *p = o; void f(void) { HEX_ENCODE(b, sizeof b, p); }"),
    ("a count past the buffer", "uint8_t b[8]; char o[16]; void f(void) { HEX_ENCODE(b, 8, o); }"),
]
ACCEPTED = ("a buffer of exactly 2 * count + 1", "uint8_t b[4]; char o[9]; void f(void) { HEX_ENCODE(b, sizeof b, o); }")


def compile_ok(directory, body):
    source = Path(directory) / "guard.c"
    source.write_text(HEADER + body + "\n")
    result = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-c", "-I", str(COMPONENT / "include"),
                             str(source), "-o", str(Path(directory) / "guard.o")], capture_output=True, text=True)
    return result.returncode == 0


def main():
    if "--help" in sys.argv[1:] or "-h" in sys.argv[1:]:
        print(__doc__)
        return 0
    with tempfile.TemporaryDirectory() as directory:
        binary = str(Path(directory) / "test_hex_text")
        subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                        "-o", binary, str(HERE / "test_hex_text.c"), str(COMPONENT / "hex_text.c"),
                        "-I", str(COMPONENT / "include")], check=True)
        status = subprocess.run([binary]).returncode
        if not compile_ok(directory, ACCEPTED[1]):
            print(f"FAIL {ACCEPTED[0]} does not compile")
            status = 1
        for name, body in REFUSED:
            if compile_ok(directory, body):
                print(f"FAIL {name} compiled")
                status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
