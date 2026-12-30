#!/usr/bin/env python3
"""The browser host's files are the engine's (lumilang-engine/web): none of them comes back here, and the view layer both repositories hold stays equal.

    python3 tools/movedcheck.py check       exit 1 when a moved file exists here again, or a shared one differs in code
    python3 tools/movedcheck.py selftest

The view layer (panel/main) is code a chip links, so the firmware keeps it; the engine's web/view is the copy its browser build is made
from. They may differ in comments and in two include names (HEADERS below), in nothing else.

A copy is found by what it holds, not by its name: a tracked file with half of the code lines of one of the engine's files is one. @req WEB-7
"""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MOVED = ("plugin/host/render/host_render.c", "plugin/host/render/host_inval.inc", "plugin/host/render/hidpi/fonts")
REEXPORTS = ("wasi.js", "contexts.js")   # tools/websim keeps these names; each only passes the engine's file on
SHARED = {f"panel/main/{name}": f"lumilang-engine/web/view/{name}" for name in
          ("plug_bundle.h", "plug_doc.c", "plug_doc.h", "plug_view.c", "plug_view.h", "theme_choice.c", "theme_choice.h")}
SHARED["panel/main/epd_frame.h"] = "lumilang-engine/web/driver/epd_frame.h"
HEADERS = {"plug_doc_types.h": "plug.h", "epd_four.h": "epd_jd79676.h"}   # the part of the firmware's header the browser build takes


WEB = "lumilang-engine/web"
ORIGINALS = ("driver/host_render.c", "driver/host_inval.inc", "js/wasi.js", "js/contexts.js", "driver/hidpi/fonts/*.c")
SHORT = 12        # a line this short (`return 0;`) says nothing about where it came from
LARGEST = 4 << 20   # no source is larger; pictures and recordings are not read
TOKEN = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|/\*.*?\*/|//[^\n]*', re.S)


def code(text):
    """The text without comments, blank lines and the names of the headers above; a string that looks like a comment stays."""
    text = TOKEN.sub(lambda token: " " if token[0].startswith("/") else token[0], text)
    for theirs, ours in HEADERS.items():
        text = text.replace(f'"{theirs}"', f'"{ours}"')
    return [" ".join(line.split()) for line in text.splitlines() if line.strip()]


def telling(text):
    return {line for line in code(text) if len(line) > SHORT}


def tracked(root):
    """Every file git tracks here; a submodule is one entry and no file, so the engine's own are not among them."""
    listed = subprocess.run(["git", "-C", str(root), "ls-files", "-z"], capture_output=True, check=True, text=True).stdout
    return [root / path for path in listed.split("\0") if path]


def copies(root, paths):
    """Each file of `paths` that holds half of the telling lines of one of the engine's files."""
    originals = [path for pattern in ORIGINALS for path in sorted((root / WEB).glob(pattern))]
    if len(originals) < len(ORIGINALS):
        return [f"{WEB} lacks a file of {', '.join(ORIGINALS)}: is the engine submodule checked out?"]
    lines = {path: telling(path.read_text()) for path in originals}
    found = []
    for path in paths:
        if not path.is_file() or path.stat().st_size > LARGEST:
            continue
        held = telling(path.read_text(errors="replace"))
        for original, wanted in lines.items():
            if 2 * len(held & wanted) >= len(wanted):
                found.append(f"{path.relative_to(root)}: a copy of {original.relative_to(root)}; use the engine's")
                break
    return found


def problems(root=ROOT, paths=None):
    found = [f"{path}: moved to lumilang-engine/web; this copy would be a second one" for path in MOVED if any((root / path).glob("*.c")) or (root / path).is_file()]
    found += copies(root, tracked(root) if paths is None else paths)
    for name in REEXPORTS:
        wanted = f'export * from "../../lumilang-engine/web/js/{name}";'
        path = root / "tools" / "websim" / name
        if not path.is_file() or code(path.read_text()) != [wanted]:
            found.append(f"tools/websim/{name}: holds more than its re-export of the engine's file; change lumilang-engine/web/js/{name}")
    for ours, theirs in SHARED.items():
        if not (root / theirs).is_file() or not (root / ours).is_file():
            found.append(f"{ours} or {theirs} is missing: is the engine submodule checked out?")
        elif code((root / ours).read_text()) != code((root / theirs).read_text()):
            found.append(f"{ours} and {theirs} differ in code: change both")
    return found


def selftest():
    """A copy of the files this check reads is clean, and each planted fault is named."""
    engine = {name: (ROOT / WEB / name).read_text() for name in ("driver/host_render.c", "driver/host_inval.inc", "js/wasi.js", "js/contexts.js",
                                                                 "driver/hidpi/fonts/hearth_body_17_2x.c")}
    driver = engine["driver/host_render.c"].splitlines(keepends=True)
    view = (ROOT / "panel/main/plug_view.c").read_text()
    faults = {
        "a moved file comes back, rewritten": ("plugin/host/render/host_render.c", "int main(void) { return 0; }\n"),
        "the driver under another name": ("plugin/host/render/host_render2.c", engine["driver/host_render.c"]),
        "most of the driver, in another folder": ("tools/preview/draw.c", "".join(driver[:len(driver) * 3 // 4])),
        "the script steps under another name": ("plugin/host/steps.h", engine["driver/host_inval.inc"]),
        "a 2x face as text": ("plugin/host/render/hidpi/face.txt", engine["driver/hidpi/fonts/hearth_body_17_2x.c"]),
        "the WASI host under another name": ("tools/websim/host.mjs", engine["js/wasi.js"]),
        "the contexts grow here again": ("tools/websim/contexts.js", "export class Contexts {}\n"),
        "a chip's view file changes alone": ("panel/main/plug_view.c", view + "int drift;\n"),
        "a string that looks like a comment changes": ("panel/main/plug_view.c", view + 'const char *drift = "/* a */";\n'),
        "the engine's view file changes alone": (f"{WEB}/view/plug_doc.h", (ROOT / WEB / "view/plug_doc.h").read_text() + "int drift;\n"),
    }
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        for path in [*SHARED, *SHARED.values(), *(f"tools/websim/{name}" for name in REEXPORTS), *(f"{WEB}/{name}" for name in engine)]:
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / path, root / path)
        own = [root / path for path in SHARED] + [root / "tools/websim" / name for name in REEXPORTS]
        assert problems(root, own) == [], problems(root, own)
        for what, (path, text) in faults.items():
            planted = root / path
            before = planted.read_text() if planted.is_file() else None
            planted.parent.mkdir(parents=True, exist_ok=True)
            planted.write_text(text)
            found = problems(root, own if path.startswith(WEB) or planted in own else [*own, planted])
            assert found and all(path in line or SHARED.get(path, "") in line for line in found), f"{what}: {found}"
            print(f"red as it should be - {what}: {found[0]}")
            planted.unlink() if before is None else planted.write_text(before)
        (root / "panel/main/plug_view.c").write_text(view + "/* a remark */   // and another\n")
        assert problems(root, own) == [], "a change in comments alone passes"
    assert code('a("/* x */"); // y') == ['a("/* x */");']
    print(f"ok: movedcheck selftest, {len(faults)} planted faults named, a comment passes")


if __name__ == "__main__":
    if sys.argv[1:] == ["selftest"]:
        selftest()
    elif sys.argv[1:] == ["check"]:
        bad = problems()
        print("\n".join(bad) or "movedcheck: no moved file came back; the shared view layer is equal in code")
        sys.exit(1 if bad else 0)
    else:
        sys.exit(__doc__)
