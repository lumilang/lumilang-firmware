#!/usr/bin/env python3
"""Show test_xpt2046_press failing when a part of the press rule is broken.

    python3 panel/test/redcheck_xpt2046_press.py

Each mutant breaks one line in a copy of xpt2046_press.h under a temporary directory, builds the test against it and expects red.
NOT RED or BROKEN MUTATION, or a test not green on the unbroken header, exits non-zero. The tree is never written. @req HW-277
"""

import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TEST = Path(__file__).resolve().parent
MAIN = TEST.parent / "main"
HEADER = TEST.parent.parent / "components" / "board_io" / "include" / "xpt2046_press.h"

# (rule, old text, new text): old occurs once in the header.
MUTANTS = [
    ("the level alone decides again", "xpt2046_contact_within(z, x, y, XPT2046_CONTACT_MOST));", "z >= XPT2046_STRONG);"),
    ("the contact is not limited", "xpt2046_contact_within(z, x, y, XPT2046_CONTACT_MOST));", "true);"),
    ("a strong level asks for the contact too", "bool strong = glass && z >= XPT2046_STRONG;", "bool strong = false;"),
    ("the path runs from the wrong end of Y", "(x + 4095 - y) * (4095 - z)", "(x + y) * (4095 - z)"),
    ("the floor ignores the noise", "int floor = (press->level + XPT2046_NOISE_SPREADS * press->spread) / 16;", "int floor = 0;"),
    ("the floor may rise over a strong level", "floor > XPT2046_STRONG ? XPT2046_STRONG : floor", "floor"),
    ("one light sample is a press", "strong || press->agreeing == 2;", "strong || press->agreeing == 1;"),
    ("one lost sample lifts it", "press->gone < XPT2046_LIFT_SAMPLES", "press->gone < 1"),
    ("lost samples are told as a still finger", "return !down || !lost;", "return true;"),
    ("the release is dated when the wait ends", "*ms -= waited;", ""),
    ("a stuck level holds it", "press->weak < XPT2046_WEAK_MOST", "press->weak < 255"),
    ("a rail is a finger", "x >= XPT2046_RAIL && x <= 4095 - XPT2046_RAIL", "x >= 0"),
]


def red(header: str) -> bool:
    """Whether the test, built against this text of the header, fails."""
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / HEADER.name).write_text(header)
        binary = Path(folder) / "test"
        subprocess.run(["cc", "-O1", "-o", str(binary), str(TEST / "test_xpt2046_press.c"), str(MAIN / "gesture.c"),
                        str(MAIN / "wake_source.c"), f"-I{folder}", f"-I{MAIN}", f"-I{TEST.parent.parent / 'lumilang' / 'include'}", "-lm"], check=True)
        return subprocess.run([str(binary)], stdout=subprocess.DEVNULL, check=False).returncode != 0


def verdict(mutant: tuple[str, str, str]) -> str:
    """What became of one mutant: red, NOT RED or BROKEN MUTATION."""
    rule, old, new = mutant
    text = HEADER.read_text()
    if text.count(old) != 1:
        return f"BROKEN MUTATION  {rule}"
    return f"{'red' if red(text.replace(old, new)) else 'NOT RED'}  {rule}"


def main() -> int:
    """Run every mutant beside the unbroken header."""
    if red(HEADER.read_text()):
        print("NOT GREEN on the unbroken header")
        return 1
    with ThreadPoolExecutor() as pool:
        verdicts = list(pool.map(verdict, MUTANTS))
    print("\n".join(verdicts))
    return any(not line.startswith("red") for line in verdicts)


if __name__ == "__main__":
    sys.exit(main())
