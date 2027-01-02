#!/usr/bin/env python3
"""Local editing's pages as the image carries them, gzipped.

    python3 plugin/plugins/local-edit/pages.py local_edit_page.html|agents.md OUT

In agents.md `{{engine}}` becomes the engine's commit, whose language this firmware speaks. @req PLG-198
"""
import gzip
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ENGINE = HERE.parents[2] / "lumilang-engine"


def packed(name):
    said = subprocess.run(["git", "-C", str(ENGINE), "rev-parse", "HEAD"], capture_output=True, text=True, check=False)
    text = (HERE / name).read_text(encoding="utf-8").replace("{{engine}}", said.stdout.strip() if said.returncode == 0 else "main")
    if name.endswith(".html"):   # without the lines that are only a comment, the indentation and a comment at a line's end
        text = re.sub(r"(?m)^ +|^ *//.*\n|   // .*$", "", text)
    return gzip.compress(text.encode(), 9, mtime=0)


if __name__ == "__main__":
    Path(sys.argv[2]).write_bytes(packed(sys.argv[1]))
