#!/usr/bin/env python3
"""Build and run test_pluginfs.c: PluginFS's own allocator/manifest/defrag
logic, against a host-memory mock block device.

    python3 panel/test/test_pluginfs.py            build and run
    python3 panel/test/test_pluginfs.py --keep      ...and keep the binary
    python3 panel/test/test_pluginfs.py --where     the cc and the sources
    python3 panel/test/test_pluginfs.py --help      this text

Exits non-zero if the build fails or any check does. test_pluginfs.c's own
header says what the suite proves and against what oracle;
panel/test/pluginfs_mock.h says what the fake block device will and will not
do.

A plain-`cc` unit test like panel/test/test_lumilang_algo.c: no pytest, no
fixtures, one `cc` and one process, no ESP-IDF and no cJSON - pluginfs.c and
this whole suite need nothing this repository does not already hold.

@req PLG-43
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))

import harness  # noqa: E402  - for CC only; see the docstring

SOURCES = [
    HERE / "test_pluginfs.c",
    HERE / "pluginfs_mock.c",
    ROOT / "panel" / "components" / "pluginfs" / "pluginfs.c",
]

INCLUDES = [
    HERE,
    ROOT / "panel" / "components" / "pluginfs" / "include",
]

WARN = ["-Wall", "-Wextra", "-Werror"]


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    if "--where" in args:
        print(f"cc     {harness.CC}")
        for s in SOURCES:
            print(f"src    {s}")
        return 0

    out = Path(tempfile.mkdtemp(prefix="pluginfs-")) / "test_pluginfs"
    cmd = [harness.CC, *WARN, "-O1", "-g", "-o", str(out)]
    cmd += [f"-I{p}" for p in INCLUDES]
    cmd += [str(s) for s in SOURCES]
    build = subprocess.run(cmd)
    if build.returncode:
        return build.returncode

    run = subprocess.run([str(out)])
    if "--keep" in args:
        print(f"binary kept at {out}")
    elif out.exists():
        out.unlink()
        out.parent.rmdir()
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
