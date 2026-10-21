#!/usr/bin/env python3
"""shipcheck - a shipped panel image carries no bench or test code. @req UI-118

    python3 tools/shipcheck.py list                                the deny list and where each entry comes from
    python3 tools/shipcheck.py check BUILD... [--expect-found]      each BUILD directory's panel.map and panel.bin

The deny list is read from the source, never typed. panel/main/CMakeLists.txt names the test switches: an if() on a
variable whose name ends in SIM, TEST or SELFTEST, or holds DEBUG. A source it appends to PANEL_SRCS under one is a
bench-only object, refused when the linker map names it. A macro it defines under one gates code: every string literal
panel/main compiles only inside such a gate (and every literal of a bench-only source) is refused when the image holds
it, unless a tracked C source outside panel/main, plugin/host and the tests holds it too, or it is shorter than 6
characters, one word or lowercase prose, which libraries share. `check` exits 1 on a finding; with `--expect-found` it
exits 1 unless every build holds one, which is how CI shows on a PANEL_SIM image that it can fail.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TEST_SWITCH = re.compile(r"(^|_)(SIM|TEST|SELFTEST)$|(^|_)DEBUG(_|$)")
SHORTEST_LITERAL = 6
COMMON = re.compile(r"[A-Za-z0-9_.-]+|[a-z ,.]+")   # one word, or lowercase prose: libraries hold the same
STRING_LITERAL = re.compile(r'"((?:\\.|[^"\\\n])*)"')
ESCAPES = {"n": "\n", "t": "\t", "r": "\r", "0": "\0", '"': '"', "\\": "\\", "'": "'"}


def switched_lines(text):
    """(test switch or None, code) per CMake line: the innermost test switch whose true branch holds the line."""
    stack = []   # [switch or None, in its else branch]
    for line in text.splitlines():
        code = line.split("#", 1)[0].strip()
        keyword = re.match(r"(if|elseif|else|endif)\s*\((.*)\)$", code, re.IGNORECASE)
        word = keyword.group(1).lower() if keyword else ""
        if word == "if":
            names = re.findall(r"[A-Za-z_][A-Za-z0-9_]*", keyword.group(2))
            stack.append([next((name for name in names if TEST_SWITCH.search(name)), None), False])
        elif word in ("elseif", "else") and stack:
            stack[-1][1] = True
        elif word == "endif" and stack:
            stack.pop()
        else:
            yield next((name for name, in_else in reversed(stack) if name and not in_else), None), code


def bench_switches(text):
    """({source file name: switch}, {macro: switch}) appended or defined under a test switch's true branch."""
    sources, macros = {}, {}
    for switch, code in switched_lines(text):
        if switch and "PANEL_SRCS" in code and "APPEND" in code:
            sources.update((source.rsplit("/", 1)[-1], switch) for source in re.findall(r"([\w./${}]+\.c)\b", code))
        if switch and "compile_definitions" in code:
            macros.update((macro, switch) for macro in re.findall(r"\b([A-Z][A-Z0-9_]+)=", code))
    return sources, macros


def without_comments(text):
    """C text with comments and character literals blanked, string literals kept, line count unchanged."""
    pattern = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.DOTALL)
    return pattern.sub(lambda match: match.group(0) if match.group(0)[0] == '"' else
                       re.sub(r"[^\n]", " ", match.group(0)), text)


def polarity(condition, macros):
    """'on' when the condition holds only with a test macro set, 'off' when only with it unset, else None."""
    for macro in macros:
        if not re.search(rf"\b{macro}\b", condition):
            continue
        if re.fullmatch(rf"\s*!\s*(defined\s*\(?\s*)?{macro}\s*\)?\s*", condition):
            return "off"
        if "||" not in condition and not re.search(rf"!\s*(defined\s*\(?\s*)?{macro}\b", condition):
            return "on"
    return None


def gated_lines(text, macros):
    """(inside a test gate, line) per C line that is no preprocessor directive."""
    stack = []   # (polarity, in its #else branch)
    for line in without_comments(text).splitlines():
        directive = re.match(r"\s*#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)", line)
        if not directive:
            if not re.match(r"\s*#", line):
                yield any(sense and (sense == "on") != in_else for sense, in_else in stack), line
            continue
        word, rest = directive.groups()
        if word.startswith("if"):
            condition = rest if word == "if" else ("!" if word == "ifndef" else "") + rest.strip()
            stack.append((polarity(condition, macros), False))
        elif word in ("elif", "else") and stack:
            stack[-1] = (stack[-1][0] if word == "else" else None, True)
        elif stack:
            stack.pop()


def literals_by_gate(text, macros, whole_file_gated):
    """({literal}, {literal}) of C text: inside a test gate, and outside every one."""
    gated, ungated = set(), set()
    for inside, line in gated_lines(text, macros):
        for literal in STRING_LITERAL.findall(line):
            (gated if inside or whole_file_gated else ungated).add(decoded(literal))
    return gated, ungated


def character(escape):
    """The character a C escape (without its backslash) stands for."""
    if escape[0] == "x":
        return chr(int(escape[1:], 16))
    if len(escape) == 3:
        return chr(int(escape, 8))
    return ESCAPES.get(escape, escape)


def decoded(literal):
    """A C literal's characters as the image stores them; printf's trailing newline dropped (it may become puts)."""
    return re.sub(r"\\(x[0-9a-fA-F]{2}|[0-7]{3}|.)", lambda match: character(match.group(1)), literal).removesuffix("\n")


def elsewhere(root):
    """Every string literal of a tracked C source an image may link: outside panel/main, the host harness and tests."""
    listed = subprocess.run(["git", "-C", str(root), "ls-files", "*.c", "*.h"], capture_output=True, text=True, check=True)
    literals = set()
    for name in listed.stdout.splitlines():
        if not name.startswith(("panel/main/", "plugin/host/")) and not re.search(r"(^|/)tests?/|(^|/)test_", name):
            text = without_comments((root / name).read_text(errors="replace"))
            literals.update(decoded(literal) for literal in STRING_LITERAL.findall(text))
    return literals


def deny_list(root=ROOT):
    """({object name: reason}, {literal: reason}); refuses an empty half, since an empty list passes every image."""
    main = root / "panel" / "main"
    sources, macros = bench_switches((main / "CMakeLists.txt").read_text())
    gated, ungated, origin = set(), elsewhere(root), {}
    for path in sorted(main.rglob("*.c")):
        whole = path.name in sources
        inside, outside = literals_by_gate(path.read_text(errors="replace"), macros, whole)
        for literal in inside - set(origin):
            origin[literal] = f"{path.relative_to(root)} ({sources[path.name] if whole else 'a test macro gate'})"
        gated |= inside
        ungated |= outside
    literals = {literal: origin[literal] for literal in sorted(gated - ungated)
                if len(literal) >= SHORTEST_LITERAL and not COMMON.fullmatch(literal)}
    objects = {f"{name}.obj": f"panel/main/CMakeLists.txt, under {switch}" for name, switch in sorted(sources.items())}
    if not objects or not literals:
        sys.exit("shipcheck: the deny list came out empty; panel/main/CMakeLists.txt or its sources changed shape")
    return objects, literals


def findings(map_text, image, objects, literals):
    """Every deny-list entry the map or the image holds."""
    linked = set(re.findall(r"([A-Za-z0-9_.-]+\.c\.obj)\b", map_text))
    found = [f"linked {name}: {reason}" for name, reason in objects.items() if name in linked]
    return found + [f"holds {literal!r}: {reason}" for literal, reason in literals.items() if literal.encode() in image]


def check(build, objects, literals):
    """The findings in one build directory's panel.map and panel.bin; refuses a directory that holds no linked panel."""
    map_path, image_path = build / "panel.map", build / "panel.bin"
    if not map_path.is_file() or not image_path.is_file():
        sys.exit(f"shipcheck: {build} holds no panel.map and panel.bin")
    map_text, image = map_path.read_text(errors="replace"), image_path.read_bytes()
    if "main.c.obj" not in map_text or len(image) < 65536:
        sys.exit(f"shipcheck: {build} is not a linked panel image")
    found = findings(map_text, image, objects, literals)
    for line in found:
        print(f"shipcheck: {build}: {line}")
    print(f"shipcheck: {build}: {len(found)} of {len(objects) + len(literals)} bench or test entries")
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list", help="print the deny list and where each entry comes from")
    checking = commands.add_parser("check", help="refuse a build whose image holds a deny-list entry")
    checking.add_argument("builds", nargs="+", type=Path, help="build directories, each holding panel.map and panel.bin")
    checking.add_argument("--expect-found", action="store_true", help="exit 1 unless every build holds one (bench images)")
    arguments = parser.parse_args()
    objects, literals = deny_list()
    if arguments.command == "list":
        for entry, reason in {**objects, **literals}.items():
            print(f"{entry!r}\t{reason}")
        return 0
    found = [bool(check(build, objects, literals)) for build in arguments.builds]
    return int(not all(found)) if arguments.expect_found else int(any(found))


if __name__ == "__main__":
    sys.exit(main())
