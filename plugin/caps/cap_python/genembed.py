#!/usr/bin/env python3
"""genembed - MicroPython's embed package for cap_python, made once per pin and port.

    python3 plugin/caps/cap_python/genembed.py   print the package directory, making it first if not cached

The package is ports/embed's output (embed.mk) for port/mpconfigport.h, its qstrs and root pointers scanned from
python_vm.c. PANEL_DEV_PYTHON=1 in the environment makes the dev session's package (DEV-49): its sources and each
capability's `python_source` adapter scanned too, under -DPANEL_DEV_PYTHON=1, cached under its own key; only that
build compiles an adapter. Cached through tools/fetchdep.py, keyed on the pin and every input here;
the firmware build (CMakeLists.txt) and the host test (plugin/test/test_cap_python.py) both read it.
Exit 0 printed a directory, 2 could not.

@req PLG-102 @req REG-7
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "tools"))
import fetchdep  # noqa: E402

PIN = HERE / "micropython.json"
CONFIG = HERE / "port" / "mpconfigport.h"
# A capability's MicroPython adapter (its capability.json `python_source`), compiled only into a dev image.
ADAPTERS = sorted(manifest.parent / json.loads(manifest.read_text())["python_source"]
                  for manifest in HERE.parent.glob("*/capability.json")
                  if "python_source" in json.loads(manifest.read_text()))
# The dev session's MicroPython-facing files (DEV-49), scanned only for a PANEL_DEV_PYTHON=1 build.
DEV_SOURCES = [HERE / "python_dev_vm.c", HERE / "python_dev_http.c", HERE / "python_dev_json.c", HERE / "python_dev_stream.c", *ADAPTERS]
DEV = os.environ.get("PANEL_DEV_PYTHON", "") == "1"
SCANNED = [HERE / "python_vm.c", HERE / "python_vm.h", HERE / "include" / "cap_python.h"]
if DEV:
    SCANNED += [*DEV_SOURCES, HERE / "python_dev.h", HERE / "include" / "cap_python_dev.h"]


def package_dir() -> Path:
    source = fetchdep.source_dir(PIN)
    digest = hashlib.sha256()
    for path in [PIN, CONFIG, Path(__file__), *SCANNED]:
        digest.update(path.read_bytes())
    scanned = [HERE / "python_vm.c"] + (DEV_SOURCES if DEV else [])
    includes = [HERE / "include"]
    if DEV:
        includes += [*(adapter.parent / "include" for adapter in ADAPTERS),
                     HERE.parents[1] / "host" / "shim",   # esp_err.h for cap_network.h's and cap_https.h's scan only
                     HERE, HERE.parent / "cap_https" / "include", HERE.parent / "cap_tcp" / "include",
                     HERE.parents[2] / "panel" / "components" / "json_stream" / "include", HERE.parents[2] / "panel" / "components" / "xml_stream" / "include"]

    def fill(work: Path):
        shutil.copy(CONFIG, work / "mpconfigport.h")
        (work / "Makefile").write_text(
            f"MICROPYTHON_TOP = {source}\n"
            f"PACKAGE_DIR = {work}/package\n"
            f"SRC_QSTR += {' '.join(map(str, scanned))}\n"
            f"CFLAGS += {' '.join(f'-I{include}' for include in includes)}{' -DPANEL_DEV_PYTHON=1' if DEV else ''}\n"
            "include $(MICROPYTHON_TOP)/ports/embed/embed.mk\n")
        made = subprocess.run(["make", "-s", "-C", str(work)], capture_output=True, text=True)
        if made.returncode:
            raise fetchdep.FetchError(f"embed.mk failed:\n{made.stdout}{made.stderr}")
        shutil.rmtree(work / "build-embed")

    return fetchdep.cached(f"micropython-embed-{'dev-' if DEV else ''}{digest.hexdigest()[:12]}", fill) / "package"


def main() -> int:
    try:
        print(package_dir())
    except fetchdep.FetchError as error:
        print(f"genembed: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
