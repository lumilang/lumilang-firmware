#!/usr/bin/env python3
"""Build and run test_screens_free_first.c on the records build: an app left frees its screen before the next.

    python3 panel/test/test_screens_free_first.py

panel_gesture.c is compiled whole. main.c is not (it starts the panel): the part that puts a view on the glass, from
EMPTY_VIEW to the end of render(), is cut out of it into main_glass.inc, so the test runs the code a panel runs. The table that
hands a plugin's fetched pictures to the engine (image_want() to s_image_ops) is cut into main_images.inc the same way.

@req DEV-72
"""

import sys
import tempfile
from pathlib import Path

from lumilang_cc import MAIN, harness, run

GLASS = "static const char *EMPTY_VIEW", "static void render(const plug_entry_t *app", "\n}\n"
IMAGES = "static bool image_want(", "static const plug_image_ops_t s_image_ops", "\n};\n"


def part(text, first, last, close):
    """main.c from `first` to the end of what `last` opens."""
    return text[text.index(first):text.index(close, text.index(last)) + len(close)]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        text = (MAIN / "main.c").read_text()
        for name, cut in (("main_glass.inc", GLASS), ("main_images.inc", IMAGES)):
            (Path(folder) / name).write_text(part(text, *cut))
        sys.exit(run("test_screens_free_first", __doc__, cflags=[f"-I{folder}", f"-I{harness.screens_dir()}"], records=True,
                     env={"GLIBC_TUNABLES": "glibc.malloc.tcache_count=0"}, extra=[(MAIN / name, []) for name in ("gesture.c", "wake_source.c")]))
