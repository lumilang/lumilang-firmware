#!/usr/bin/env python3
"""The wasm32 module is the same at any path: a __FILE__ of another length moves .rodata, and instruction counts with it.

    python3 tools/wasmsim/test_path_free.py

@req CI-55
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import wasmsim  # noqa: E402


def probe_objects(home):
    """The object bytes of a __FILE__ compiled in each build directory, all of them under `home`."""
    environment = {name: value for name, value in os.environ.items() if name != "FETCHDEP_CACHE"}
    with mock.patch.dict(os.environ, dict(environment, HOME=str(home)), clear=True), \
            mock.patch.multiple(wasmsim, ROOT=home / "checkout", LVGL=home / "lvgl", CJSON=home / "cjson"):
        objects = []
        for directory in (wasmsim.ROOT, wasmsim.LVGL, wasmsim.CJSON, wasmsim.harness.fetchdep.cache_root() / "patched"):
            directory.mkdir(parents=True)
            source = directory / "probe.c"
            source.write_text("const char *probe_file(void) { return __FILE__; }\n")
            compiled = source.with_suffix(".o")
            subprocess.run([wasmsim.CC, "-c", str(source), "-o", str(compiled), *wasmsim.target_flags()], check=True)
            objects.append(compiled.read_bytes())
        return objects


def refused(module):
    try:
        wasmsim.refuse_build_directories(module)
    except wasmsim.Refused:
        return True
    return False


def main():
    with tempfile.TemporaryDirectory() as scratch:
        short, long = (probe_objects(Path(scratch) / name) for name in ("h", "a-home-of-quite-another-length"))
        leaking, clean = Path(scratch) / "leaking.wasm", Path(scratch) / "clean.wasm"
        leaking.write_bytes(f"{wasmsim.LVGL}/src/lv_array.c".encode())
        clean.write_bytes(b"lvgl/src/lv_array.c")
        held = [("two HOME lengths compile to the same objects", short == long),
                ("a module holding a build directory is refused", refused(leaking)),
                ("a module naming mapped directories passes", not refused(clean))]
    failures = [name for name, holds in held if not holds]
    for name in failures:
        print(f"FAIL {name}")
    print(f"test_path_free: {len(held) - len(failures)} of {len(held)} hold")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
