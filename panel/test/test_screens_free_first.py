#!/usr/bin/env python3
"""Build and run test_screens_free_first.c on the records build: what is not on the glass holds no memory.

    python3 panel/test/test_screens_free_first.py

panel_gesture.c is compiled whole. main.c is not (it starts the panel): the part that puts a view on the glass, from
EMPTY_VIEW to the end of render(), is cut out of it into main_glass.inc, so the test runs the code a panel runs.

@req DEV-72 @req UI-3
"""

import sys
import tempfile
from pathlib import Path

from lumilang_cc import MAIN, harness, run

FIRST, LAST = "static const char *EMPTY_VIEW", "static void render(const plug_entry_t *app"


def glass_part(text):
    end = text.index("\n}\n", text.index(LAST)) + 3
    return text[text.index(FIRST):end]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / "main_glass.inc").write_text(glass_part((MAIN / "main.c").read_text()))
        sys.exit(run("test_screens_free_first", __doc__, cflags=[f"-I{folder}", f"-I{harness.screens_dir()}"], records=True,
                     env={"GLIBC_TUNABLES": "glibc.malloc.tcache_count=0"}, extra=[(MAIN / name, []) for name in ("gesture.c", "wake_source.c")]))
