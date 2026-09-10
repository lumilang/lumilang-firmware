#!/usr/bin/env python3
"""Build and run test_plug_requires.c: the "requires" decision behind
PLG-47's install-time dependency check, against a fake running-image
predicate and a mock-backed PluginFS - no MQTT, no real flash.

    python3 panel/test/test_plug_requires.py            build and run
    python3 panel/test/test_plug_requires.py --keep      ...and keep the binary
    python3 panel/test/test_plug_requires.py --where     the cc and the sources
    python3 panel/test/test_plug_requires.py --help      this text

Exits non-zero if the build fails or any check does. A plain-`cc` unit test
like panel/test/test_pluginfs.py: no pytest, no ESP-IDF, no cJSON - just
plug_requires.c and the pieces of PluginFS it calls into.

@req PLG-47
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
    HERE / "test_plug_requires.c",
    HERE / "pluginfs_mock.c",
    ROOT / "panel" / "main" / "plug_requires.c",
    ROOT / "panel" / "components" / "pluginfs" / "pluginfs.c",
]

INCLUDES = [
    HERE,
    ROOT / "panel" / "main",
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

    out = Path(tempfile.mkdtemp(prefix="plug-requires-")) / "test_plug_requires"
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
