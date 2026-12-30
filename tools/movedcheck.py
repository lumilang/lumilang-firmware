#!/usr/bin/env python3
"""The browser host's files are the engine's (lumilang-engine/web): none of them comes back here, and the view layer both repositories hold stays equal.

    python3 tools/movedcheck.py check       exit 1 when a moved file exists here again, or a shared one differs in code
    python3 tools/movedcheck.py selftest

The view layer (panel/main) is code a chip links, so the firmware keeps it; the engine's web/view is the copy its browser build is made
from. They may differ in comments and in the header each includes for the document types, in nothing else. @req WEB-7
"""
import re
import shutil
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


def code(text):
    """The text without comments, blank lines and the names of the headers above."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    for theirs, ours in HEADERS.items():
        text = text.replace(f'"{theirs}"', f'"{ours}"')
    return [" ".join(line.split()) for line in text.splitlines() if line.strip()]


def problems(root=ROOT):
    found = [f"{path}: moved to lumilang-engine/web; this copy would be a second one" for path in MOVED if any((root / path).glob("*.c")) or (root / path).is_file()]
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
    faults = {
        "a moved file comes back": ("plugin/host/render/host_render.c", "int main(void) { return 0; }\n"),
        "a 2x face comes back": ("plugin/host/render/hidpi/fonts/hearth_body_17_2x.c", "int x;\n"),
        "the WASI host grows here again": ("tools/websim/wasi.js", "export class Wasi {}\n"),
        "the contexts grow here again": ("tools/websim/contexts.js", "export class Contexts {}\n"),
        "a chip's view file changes alone": ("panel/main/plug_view.c", (ROOT / "panel/main/plug_view.c").read_text() + "int drift;\n"),
        "the engine's view file changes alone": ("lumilang-engine/web/view/plug_doc.h", (ROOT / "lumilang-engine/web/view/plug_doc.h").read_text() + "int drift;\n"),
    }
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        for path in [*SHARED, *SHARED.values(), *(f"tools/websim/{name}" for name in REEXPORTS)]:
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / path, root / path)
        assert problems(root) == [], problems(root)
        for what, (path, text) in faults.items():
            before = (root / path).read_text() if (root / path).is_file() else None
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).write_text(text)
            found = problems(root)
            assert len(found) == 1, f"{what}: {found}"
            print(f"red as it should be - {what}: {found[0]}")
            (root / path).unlink() if before is None else (root / path).write_text(before)
        assert problems(root) == [], problems(root)
    print(f"ok: movedcheck selftest, {len(faults)} planted faults named")


if __name__ == "__main__":
    if sys.argv[1:] == ["selftest"]:
        selftest()
    elif sys.argv[1:] == ["check"]:
        bad = problems()
        print("\n".join(bad) or "movedcheck: no moved file came back; the shared view layer is equal in code")
        sys.exit(1 if bad else 0)
    else:
        sys.exit(__doc__)
