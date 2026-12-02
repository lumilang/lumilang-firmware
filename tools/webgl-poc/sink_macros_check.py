#!/usr/bin/env python3
"""sink_macros_check - no firmware or CI build sets the WebGL proof of concept's two macros. @req CAP-15

    sink_macros_check.py check      the names appear only in the files that read or document them, and are defined nowhere
    sink_macros_check.py selftest   a made-up build file that sets one is refused

With both macros unset, lumilang.c preprocesses to main's bytes; only tools/webgl-poc/run.py adds them, to the wasm build.
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NAMES = re.compile(r"LUMILANG_(SHAPE|SCENE)_SINK")
DEFINES = re.compile(r"#\s*(define|undef)\s+LUMILANG_(SHAPE|SCENE)_SINK|-D\s*LUMILANG_(SHAPE|SCENE)_SINK")
MAY_NAME = ("tools/webgl-poc/", "lumilang/engine/lumilang_poly_raster.inc", "lumilang/engine/lumilang_scene3d.inc", "lumilang/CLAUDE.md",
            "lumilang/engine/CLAUDE.md")


def findings(texts):
    """Problems in {path: text}: a name outside the files that may carry it, or a define anywhere but the proof's own runner."""
    problems = []
    for path, text in sorted(texts.items()):
        if not NAMES.search(text):
            continue
        if not path.startswith(MAY_NAME):
            problems.append(f"{path}: names LUMILANG_SHAPE_SINK or LUMILANG_SCENE_SINK, which only the proof of concept's files may")
        elif DEFINES.search(text) and not path.startswith("tools/webgl-poc/"):
            problems.append(f"{path}: defines a sink macro; only tools/webgl-poc/run.py sets one")
    return problems


def tracked_texts():
    names = subprocess.run(["git", "-C", str(ROOT), "ls-files", "-z"], capture_output=True, check=True).stdout.decode().split("\0")
    texts = {}
    for name in filter(None, names):
        path = ROOT / name
        if path.is_file() and not path.is_symlink():
            texts[name] = path.read_text(errors="ignore")
    return texts


def main(arguments):
    if arguments[:1] == ["selftest"]:
        clean = {"panel/CMakeLists.txt": "add_compile_options(-Wall)"}
        dirty = {"panel/CMakeLists.txt": "add_compile_options(-DLUMILANG_SHAPE_SINK=1)"}
        redefined = {"lumilang/engine/lumilang_scene3d.inc": "#define LUMILANG_SCENE_SINK 1"}
        if findings(clean) or not findings(dirty) or not findings(redefined):
            sys.exit("sink_macros_check: selftest: a build file that sets a macro was not refused")
        print("selftest ok")
        return
    if arguments != ["check"]:
        print(__doc__)
        sys.exit(0 if arguments in (["-h"], ["--help"]) else 2)
    problems = findings(tracked_texts())
    sys.exit("\n".join(problems)) if problems else print("ok: no build sets LUMILANG_SHAPE_SINK or LUMILANG_SCENE_SINK")


if __name__ == "__main__":
    main(sys.argv[1:])
