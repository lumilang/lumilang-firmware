#!/usr/bin/env python3
"""Build and run test_shell_layers.c, the console strip and the FPS graph in their layers, and test_builtin_load.c, the pairing
screen read piece by piece from the bundle against its own text, on the records build.

    python3 panel/test/test_shell_layers.py            build and run
    python3 panel/test/test_shell_layers.py --where    the cc and sources it found
    python3 panel/test/test_shell_layers.py --help     this text

Exits non-zero if the build fails or any check does.

@req NET-3 @req UI-33 @req FMT-31
"""

import sys
import tempfile
from pathlib import Path

from lumilang_cc import MAIN, harness, run

sys.path.insert(0, str(MAIN / "screens"))
import screenpack  # noqa: E402

if __name__ == "__main__":
    packed = f"-I{harness.screens_dir()}"   # builtin_doc.c's builtin_docs.inc
    code = run("test_shell_layers", __doc__, cflags=[packed], records=True)
    if code is None:
        sys.exit(0)
    with tempfile.TemporaryDirectory() as folder:
        whole = dict(screenpack.texts())["pair"]
        (Path(folder) / "pair_text.inc").write_text(",\n".join(map(str, whole)) + ", 0\n")
        sys.exit(run("test_builtin_load", __doc__, cflags=[f"-I{folder}", packed], records=True) or code)
