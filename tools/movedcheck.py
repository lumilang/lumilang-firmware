#!/usr/bin/env python3
"""The browser host's files are the engine's (lumilang-engine/web): none of them comes back here, and the view layer both repositories hold stays equal.

    python3 tools/movedcheck.py check       exit 1 when a moved file exists here again, or a shared one differs in code
    python3 tools/movedcheck.py selftest

The view layer (panel/main) is code a chip links, so the firmware keeps it; the engine's web/view is the copy its browser build is made
from. They may differ in comments and in the header each includes for the document types, in nothing else. @req WEB-7
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MOVED = ("plugin/host/render/host_render.c", "plugin/host/render/host_inval.inc", "plugin/host/render/hidpi/fonts")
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
    for ours, theirs in SHARED.items():
        if not (root / theirs).is_file() or not (root / ours).is_file():
            found.append(f"{ours} or {theirs} is missing: is the engine submodule checked out?")
        elif code((root / ours).read_text()) != code((root / theirs).read_text()):
            found.append(f"{ours} and {theirs} differ in code: change both")
    return found


def selftest():
    assert code('a /* x */ b\n\n#include "plug_doc_types.h"\n') == ["a b", '#include "plug.h"']
    assert code("int a = 1;") != code("int a = 2;")
    print("ok: movedcheck selftest")


if __name__ == "__main__":
    if sys.argv[1:] == ["selftest"]:
        selftest()
    elif sys.argv[1:] == ["check"]:
        bad = problems()
        print("\n".join(bad) or "movedcheck: no moved file came back; the shared view layer is equal in code")
        sys.exit(1 if bad else 0)
    else:
        sys.exit(__doc__)
