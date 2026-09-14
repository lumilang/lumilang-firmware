#!/usr/bin/env python3
"""Build and run test_plug_stored.c: plug_open() lending stored bytes to a
host app, and ending the loan (PLG-49). Real plug.c against the host shims;
no PluginFS, no runtime.

    python3 panel/test/test_plug_stored.py

@req PLG-49
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
HOST = ROOT / "plugin" / "host"
sys.path.insert(0, str(HOST))

import harness  # noqa: E402  - for CC only

SOURCES = [
    HERE / "test_plug_stored.c",
    ROOT / "panel" / "components" / "plug" / "plug.c",
    HOST / "core" / "host_shim.c",
    HOST / "core" / "host_tasks.c",
]
INCLUDES = [HOST / "shim", ROOT / "panel" / "components" / "plug" / "include"]


def main():
    with tempfile.TemporaryDirectory(prefix="plug-stored-") as td:
        out = Path(td) / "run"
        cmd = [harness.CC, "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-pthread",
               "-o", str(out)]
        cmd += [f"-I{p}" for p in INCLUDES] + [str(s) for s in SOURCES]
        if subprocess.run(cmd).returncode:
            return 1
        return subprocess.run([str(out)]).returncode


if __name__ == "__main__":
    sys.exit(main())
