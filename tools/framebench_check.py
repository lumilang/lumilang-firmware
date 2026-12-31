#!/usr/bin/env python3
"""framebench_check - the frame-timing capability is off in every CI and release image and on only in a lab build (MEA-12).

    framebench_check.py check      the stamps expand to nothing without the switch; every use of the hook sits under #if LUMILANG_FRAMEBENCH; no CI file
                                  or image recipe sets PANEL_FRAMEBENCH; the published-image and site greps name framebench-module; plugc's flag is empty unset
    framebench_check.py selftest   each of those fails on a seeded fault

Reads the tree only; no build. The image identity and the section sizes with the switch off are measured by a real build (the report names them). @req MEA-12
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HEADER = "lumilang/include/lumilang_framebench.h"
GUARDED_NAMES = ("lumilang_frame_hook", "lumilang_redraw_area", "frame_tasks_queued", "framebench_run_host", "framebench_suite_host", "s_frame_patch", "s_bench_add", "LUMILANG_FRAME_POINTS")
SOURCE_SUFFIXES = (".c", ".inc", ".h")
SOURCE_ROOTS = ("lumilang", "lumilang-engine/web", "panel/main", "plugin/host/render", "components")
SWITCH_OWNERS = {HEADER, "panel/main/CMakeLists.txt", "lumilang/ports/esp-idf/lumilang/CMakeLists.txt", "plugin/plugc.py", "lumilang-engine/web/driver/host_render.c",
                 "tools/framebench.py", "tools/framebench_check.py", "tools/test_framebench.py", "requirements.yml", "panel/CLAUDE.md", "CLAUDE.md"}
MODULE_MARK = "framebench-module"   # the module's own name in every answer it prints, so a grep of a published image or site finds it
GREPS = (".github/workflows-src/110-pages/030-nothing-internal-in-what-publishes.part", ".github/workflows-src/030-panel/040-the-two-images-and-what.part")


def sources(root):
    for top in SOURCE_ROOTS:
        for path in sorted((root / top).rglob("*")):
            if path.suffix in SOURCE_SUFFIXES and path.is_file() and "build" not in path.parts and "managed_components" not in path.parts:
                yield path


def unguarded(text, names):
    """The (line, name) of each use of `names` outside an `#if LUMILANG_FRAMEBENCH` block (an `#else` or `#elif` ends the block)."""
    stack, found = [], []
    for number, line in enumerate(text.splitlines(), 1):
        stripped = line.strip()
        if re.match(r"#\s*if", stripped):
            stack.append(bool(re.match(r"#\s*if\s+LUMILANG_FRAMEBENCH\b", stripped)))
        elif re.match(r"#\s*(else|elif)", stripped) and stack:
            stack[-1] = False
        elif re.match(r"#\s*endif", stripped) and stack:
            stack.pop()
        elif not any(stack) and "LUMILANG_FRAME_STAMP(" not in line:   # a stamp's arguments are dropped with it
            found += [(number, name) for name in names if re.search(rf"\b{name}\b", line)]
    return found


def check_macro_is_nothing(root):
    snippet = '#include "lumilang_framebench.h"\nLUMILANG_FRAME_STAMP(LUMILANG_FRAME_BEGIN, 0, 0);\n'
    with tempfile.NamedTemporaryFile("w", suffix=".c", delete=False) as handle:
        handle.write(snippet)
    out = subprocess.run(["cc", "-E", "-P", f"-I{root / 'lumilang/include'}", handle.name], capture_output=True, text=True)
    Path(handle.name).unlink()
    if out.returncode:
        return [f"{HEADER}: the preprocessor refused it ({out.returncode}): {out.stderr[-200:]}"]
    body = [line.strip() for line in out.stdout.splitlines() if line.strip()]
    return [] if body == ["((void) 0);"] else [f"{HEADER}: without the switch a stamp preprocesses to {body}, not ((void) 0);"]


def check_guarded(root):
    problems = []
    for path in sources(root):
        relative = str(path.relative_to(root))
        if relative == HEADER:
            continue
        for number, name in unguarded(path.read_text(errors="replace"), GUARDED_NAMES):
            problems.append(f"{relative}:{number}: {name} outside #if LUMILANG_FRAMEBENCH")
    return problems


def check_switch_unset(root):
    problems = []
    for pattern in (".github/**/*", "plugin/targets.json", "panel/sdkconfig*", "plugin/host/harness.py", "tools/wasmsim/*.py", "lumilang/render_harness/build.py"):
        for path in sorted(root.glob(pattern)):
            if path.is_file() and re.search(r"PANEL_FRAMEBENCH|LUMILANG_FRAMEBENCH", path.read_text(errors="replace")):
                problems.append(f"{path.relative_to(root)} sets the frame-timing switch: only a lab build may")
    for path in sources(root):
        relative = str(path.relative_to(root))
        if relative not in SWITCH_OWNERS and re.search(r"PANEL_FRAMEBENCH", path.read_text(errors="replace")):
            problems.append(f"{relative} names PANEL_FRAMEBENCH and is not a seam owner")
    return problems


def check_greps(root):
    missing = [name for name in GREPS if MODULE_MARK not in (root / name).read_text()]
    return [f"{name}: the published-artifact grep does not name {MODULE_MARK}" for name in missing]


def check_plugc(root):
    sys.path.insert(0, str(root / "plugin"))
    import plugc
    flag = plugc.framebench_flag({})
    return [] if flag.strip() == '-DPANEL_FRAMEBENCH=""' else [f"plugc.framebench_flag({{}}) is {flag!r}: unset must pass an empty value"]


def check(root=ROOT):
    return check_macro_is_nothing(root) + check_guarded(root) + check_switch_unset(root) + check_greps(root) + check_plugc(root)


def selftest():
    """Each rule on a fault: an unguarded use, a guarded use, a switch set in CI, a grep without the token."""
    fails = []
    bad = "int a;\n#if LUMILANG_FRAMEBENCH\nx = lumilang_frame_hook;\n#endif\ny = lumilang_frame_hook;\n"
    if [name for _, name in unguarded(bad, GUARDED_NAMES)] != ["lumilang_frame_hook"]:
        fails.append("the unguarded-use rule missed a use outside the block, or flagged one inside it")
    if unguarded("#if LUMILANG_FRAMEBENCH\n#else\nx = lumilang_frame_hook;\n#endif\n", GUARDED_NAMES) == []:
        fails.append("the unguarded-use rule treated an #else arm as guarded")
    with tempfile.TemporaryDirectory() as scratch:
        tree = Path(scratch)
        for relative in (".github/workflows/build.yml", HEADER):
            (tree / relative).parent.mkdir(parents=True, exist_ok=True)
        (tree / ".github/workflows/build.yml").write_text("env: {PANEL_FRAMEBENCH: x}\n")
        if not check_switch_unset(tree):
            fails.append("the switch-set-in-CI rule missed PANEL_FRAMEBENCH in a workflow")
        for name in GREPS:
            (tree / name).parent.mkdir(parents=True, exist_ok=True)
            (tree / name).write_text("grep @@TS\n")
        if len(check_greps(tree)) != len(GREPS):
            fails.append("the greps rule accepted a grep without @@FRAME")
        (tree / HEADER).write_text("#pragma once\n#define LUMILANG_FRAME_STAMP(point, value, area) do { } while (0)\n")
        if not check_macro_is_nothing(tree):
            fails.append("the expansion rule accepted a stamp that is not ((void) 0)")
    return fails


def main(argv):
    if len(argv) == 2 and argv[1] in ("-h", "--help"):
        print(__doc__)
        return 0
    if len(argv) != 2 or argv[1] not in ("check", "selftest"):
        print(__doc__)
        return 2
    problems = selftest() if argv[1] == "selftest" else check()
    for problem in problems:
        print(("selftest failed: " if argv[1] == "selftest" else "framebench_check: ") + problem)
    if not problems:
        print(f"framebench_check {argv[1]}: ok")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
