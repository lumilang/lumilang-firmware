#!/usr/bin/env python3
"""freeze_asyncio - MicroPython's asyncio, unchanged, frozen into one C file for cap_python's session.

Its files keep their relative imports, which python_dev_async.c answers while it loads them; panel_asyncio.py stands in
place of their __init__.py (sockets, loading by name). @req PLG-191
"""
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
FILES = ("task", "core", "funcs", "event", "lock")
ORIGIN = "/* Frozen from MicroPython's extmod/asyncio by freeze_asyncio.py. Its licence:\n"


class Moved(Exception):
    """mpy-cross or mpy-tool.py refused."""


def freeze(tree: Path, mpy_cross: Path, qstrs: Path, work: Path) -> str:
    """The C file, its strings those `qstrs` (genhdr/qstrdefs.preprocessed.h) lacks. -O2: no asserts, line numbers kept."""
    shutil.copy(HERE / "panel_asyncio.py", work / "asyncio.py")
    for name in FILES:
        shutil.copy(tree / "extmod/asyncio" / f"{name}.py", work / f"{name}.py")
    names = [f"{name}.mpy" for name in ("asyncio", *FILES)]
    for command in (*([mpy_cross, "-O2", "-msmall-int-bits=31", "-o", name, name[:-4] + ".py"] for name in names),
                    [sys.executable, tree / "tools/mpy-tool.py", "-f", "-mlongint-impl", "longlong", "-q", qstrs, *names]):
        run = subprocess.run([str(part) for part in command], cwd=work, capture_output=True, text=True)
        if run.returncode:
            raise Moved(f"{Path(str(command[0])).name}: {run.stdout}{run.stderr}")
    text, guards = re.subn(r"#if MICROPY_LONGINT_IMPL != \d+\n#error [^\n]*\n#endif\n", "", run.stdout)
    if guards != 1 or "mp_type_int" in text:   # it holds no integer past a small one, so a 64-bit host's build may take it
        raise Moved("mpy-tool.py: its check of the long integers is not the one known, or a module holds one")
    return ORIGIN + (tree / "LICENSE").read_text().split("\n--")[0] + " */\n" + text
