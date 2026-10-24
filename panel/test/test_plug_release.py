#!/usr/bin/env python3
"""Build and run test_plug_release.c: a stopped plugin, or one whose init() refused, has its I2C and UART handles
and BLE scan closed by the runtime, through the plug_release_owner() plugc generates (PLG-37).

    python3 panel/test/test_plug_release.py

@req PLG-37
"""
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
HOST = ROOT / "plugin" / "host"
CAPS = ROOT / "plugin" / "caps"
sys.path.insert(0, str(HOST))
sys.path.insert(0, str(ROOT / "plugin"))

import harness  # noqa: E402  - for CC only
import plugc  # noqa: E402

CAPABILITIES = ["cap_i2c", "cap_uart", "cap_ble"]
SOURCES = [
    HERE / "test_plug_release.c",
    ROOT / "panel" / "components" / "plug" / "plug.c",
    HOST / "core" / "host_shim.c",
    HOST / "core" / "host_tasks.c",
    *(CAPS / name / f"{name}.c" for name in CAPABILITIES),
    *(HOST / "fakes" / f"fake_{name}.c" for name in CAPABILITIES),
]
INCLUDES = [HOST / "shim", HOST / "fakes", ROOT / "panel" / "components" / "plug" / "include",
            *(CAPS / name / "include" for name in CAPABILITIES)]


def main():
    with tempfile.TemporaryDirectory(prefix="plug-release-") as directory:
        generated = Path(directory) / "release.c"
        generated.write_text("\n".join(['#include "plug.h"', *plugc.owner_release(CAPABILITIES)]) + "\n")
        out = Path(directory) / "run"
        command = [harness.CC, "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-pthread", "-o", str(out)]
        command += [f"-I{path}" for path in INCLUDES] + [str(source) for source in [*SOURCES, generated]]
        if subprocess.run(command).returncode:
            return 1
        return subprocess.run([str(out)]).returncode


if __name__ == "__main__":
    sys.exit(main())
