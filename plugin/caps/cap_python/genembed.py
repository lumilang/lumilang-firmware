#!/usr/bin/env python3
"""genembed - MicroPython's embed package for cap_python, made once per pin and port.

    python3 plugin/caps/cap_python/genembed.py   print the package directory, making it first if not cached

The package is ports/embed's output (embed.mk) for port/mpconfigport.h, its qstrs and root pointers
scanned from python_vm.c and each capability's `python_source` adapter too. Cached through
tools/fetchdep.py, keyed on the pin and every input here;
the firmware build (CMakeLists.txt) and the host test (plugin/test/test_cap_python.py) both read it.
Exit 0 printed a directory, 2 could not.

@req PLG-102 @req REG-7
"""
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "tools"))
import fetchdep  # noqa: E402

PIN = HERE / "micropython.json"
CONFIG = HERE / "port" / "mpconfigport.h"
# A capability's MicroPython adapter (its capability.json `python_source`): its qstrs are this package's.
ADAPTERS = sorted(manifest.parent / json.loads(manifest.read_text())["python_source"]
                  for manifest in HERE.parent.glob("*/capability.json")
                  if "python_source" in json.loads(manifest.read_text()))
SCANNED = [HERE / "python_vm.c", HERE / "python_vm.h", HERE / "include" / "cap_python.h", *ADAPTERS]


def package_dir() -> Path:
    source = fetchdep.source_dir(PIN)
    digest = hashlib.sha256()
    for path in [PIN, CONFIG, Path(__file__), *SCANNED]:
        digest.update(path.read_bytes())

    def fill(work: Path):
        shutil.copy(CONFIG, work / "mpconfigport.h")
        (work / "Makefile").write_text(
            f"MICROPYTHON_TOP = {source}\n"
            f"PACKAGE_DIR = {work}/package\n"
            f"SRC_QSTR += {HERE}/python_vm.c {' '.join(map(str, ADAPTERS))}\n"
            f"CFLAGS += -I{HERE}/include {' '.join(f'-I{adapter.parent}/include' for adapter in ADAPTERS)}\n"
            "include $(MICROPYTHON_TOP)/ports/embed/embed.mk\n")
        made = subprocess.run(["make", "-s", "-C", str(work)], capture_output=True, text=True)
        if made.returncode:
            raise fetchdep.FetchError(f"embed.mk failed:\n{made.stdout}{made.stderr}")
        shutil.rmtree(work / "build-embed")

    return fetchdep.cached(f"micropython-embed-{digest.hexdigest()[:12]}", fill) / "package"


def main() -> int:
    try:
        print(package_dir())
    except fetchdep.FetchError as error:
        print(f"genembed: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
