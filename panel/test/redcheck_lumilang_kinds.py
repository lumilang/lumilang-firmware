#!/usr/bin/env python3
"""Show test_lumilang_repeat.py failing at each site that counts a state value of another kind than its place reads.

    python3 panel/test/redcheck_lumilang_kinds.py [PART]    only the mutations whose label holds PART

Evidence for the suite, not part of it (redcheck_lumilang_scope.py's shape): each mutation turns one count off in
lumilang/engine, runs test_lumilang_repeat.py and puts the bytes back in a `finally`. A site the test does not see prints
`GREEN`, a mutation that matches no line prints `SKIP`; either exits non-zero. It will not start unless the test is
green first. Not in CI: it rewrites source files.

@req UI-142
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
ENGINE = ROOT / "lumilang" / "engine"
TEST = ROOT / "panel" / "test" / "test_lumilang_repeat.py"

# (label, file, line as written, line broken)
MUTATIONS = [
    ("an expression's name", "lumilang_scope.inc", "bool number = read_as_number(n);", "bool number = lumiv_is_num(n);"),
    ("a flag", "lumilang_prop.inc", "known = read_as_number(val);", "known = lumiv_is_num(val);"),
    ("a bar's value", "lumilang_layout.inc", "return read_as_number(number) ? bound_hold", "return lumiv_is_num(number) ? bound_hold"),
    ("a rotation", "lumilang_build.inc", "raw = read_as_number(n) ? lumiv_dbl(n) : 0.0;", "raw = lumiv_is_num(n) ? lumiv_dbl(n) : 0.0;"),
    ("a size", "lumilang_build.inc", "s.px = read_as_number(n) ? lumiv_int(n, min) : min;", "s.px = lumiv_is_num(n) ? lumiv_int(n, min) : min;"),
    ("an at coordinate", "lumilang_build.inc", "v = read_as_number(n) ? lumiv_dbl(n) : 0.0;\n        if (reads)", "v = lumiv_is_num(n) ? lumiv_dbl(n) : 0.0;\n        if (reads)"),
    ("a toggle at build", "lumilang_build.inc", "        read_as_number(number);   /* a value of another kind is off, counted */\n", ""),
    ("a toggle patched", "lumilang.c", "        read_as_number(reading);   /* a value of another kind is off, counted */\n", ""),
    ("an image's name", "lumilang_image.inc", "    else if (lumiv_ok(v)) kind_refused();\n", ""),
    ("an image's absent key counted", "lumilang_image.inc", "    else if (lumiv_ok(v)) kind_refused();", "    else kind_refused();"),
    ("a picture counted", "lumilang_image.inc", "    if (lumiv_is_obj(v)) *blk = image_inline(lumiv_get(v, LUMIK_DATA), had);\n    else if",
     "    if (lumiv_is_obj(v)) { *blk = image_inline(lumiv_get(v, LUMIK_DATA), had); kind_refused(); }\n    else if"),
    ("a parameter an expression reads", "lumilang_scope.inc", "    } else if (lumiv_ok(pv)) {\n        kind_refused();   /* a string, flag, list or plain object is no number */\n    }\n    return true;", "    }\n    return true;"),
    ("any kind", "lumilang_display.inc", "    if (lumiv_ok(value)) kind_refused();\n    return false;", "    return false;"),
    ("an absent key counted", "lumilang_display.inc", "    if (lumiv_ok(value)) kind_refused();\n    return false;", "    kind_refused();\n    return false;"),
]


def test_is_green():
    return subprocess.run([sys.executable, str(TEST)], capture_output=True, text=True).returncode == 0


def main():
    if "-h" in sys.argv or "--help" in sys.argv:
        print(__doc__)
        return 0
    part = sys.argv[1] if len(sys.argv) > 1 else ""
    if not test_is_green():
        print("redcheck_lumilang_kinds: test_lumilang_repeat.py is not green before any mutation")
        return 1
    left = 0
    for label, name, old, new in (mutation for mutation in MUTATIONS if part in mutation[0]):
        path = ENGINE / name
        source = path.read_text()
        if source.count(old) != 1:
            print(f"SKIP   {label}: its line is in {name} {source.count(old)} times")
            left += 1
            continue
        path.write_text(source.replace(old, new))
        try:
            red = not test_is_green()
        finally:
            path.write_text(source)
        print(("red    " if red else "GREEN  ") + label)
        left += not red
    print(f"redcheck_lumilang_kinds: {left} mutation(s) left green or skipped")
    return 1 if left else 0


if __name__ == "__main__":
    sys.exit(main())
