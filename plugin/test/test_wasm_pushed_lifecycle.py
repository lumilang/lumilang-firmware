#!/usr/bin/env python3
# @req PLG-48
# @req PLG-49
# @req PLG-50
"""
The install -> load -> run -> uninstall round trip, host-tier, cycled.

plugin/test/wasm_pushed_lifecycle.c is the driver; this builds it (real
cap_wasm, PluginFS's own host-memory mock) and runs it against wasm-host's
own module - the same bytes PLG-12's module host carries, built the same way
plugin/test/test_wasm_conformance.py already builds it, read out of
wasm-host's own CMakeLists.txt rather than a second copy of the build line.

    python3 plugin/test/test_wasm_pushed_lifecycle.py [cycles]
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))
import harness                                              # noqa: E402
import test_wasm_conformance as conformance                 # noqa: E402


def main(argv):
    cycles = argv[1] if len(argv) > 1 else "5"
    work = Path(tempfile.mkdtemp(prefix="pushed-lifecycle-"))
    try:
        driver = harness.pushed_lifecycle_driver()
    except harness.Refused as exc:
        print(f"refused: {exc}", file=sys.stderr)
        return 2

    import subprocess
    import os
    mod = conformance.build_module("wasm-host", work / "wasm-host",
                                    {"WASI_SDK": os.environ.get("WASI_SDK", "")})
    print(f"module: {mod.name}, {mod.stat().st_size} bytes, {cycles} cycle(s)")
    r = subprocess.run([str(driver), str(mod), cycles],
                       capture_output=True, text=True)
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    return r.returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv))
