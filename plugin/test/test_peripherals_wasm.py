#!/usr/bin/env python3
# @req PLG-104
# @req PLG-105
# @req PLG-184
"""sensor-echo-wasm's module under the real WAMR, onto the real cap_i2c and cap_uart over a mock bus and port.

    python3 plugin/test/test_peripherals_wasm.py

Builds the module from the plugin's own CMakeLists.txt (test_wasm_conformance.build_module) and the driver
peripherals_wasm.c against WAMR's host build (harness.wasm_real_parts), then runs it. Needs WASI_SDK and WAMR_HOST,
which a lab has; exits 2 when either is missing, never 0.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "plugin" / "host"))
sys.path.insert(0, str(ROOT / "plugin" / "test"))
import harness  # noqa: E402
import test_wasm_conformance as conformance  # noqa: E402


def main():
    if not os.environ.get("WASI_SDK"):
        print("test_peripherals_wasm: WASI_SDK is not set; nothing was run", file=sys.stderr)
        return 2
    try:
        work = Path(tempfile.mkdtemp(prefix="peripherals-wasm-"))
        module = conformance.build_module("sensor-echo-wasm", work / "module", conformance.toolchain_env())
        interpreter, wamr_includes, extra = harness.wasm_real_parts()
    except (conformance.Refused, harness.Refused) as refusal:
        print(f"test_peripherals_wasm: refused: {refusal}", file=sys.stderr)
        return 2
    sources = [ROOT / "plugin" / "test" / "peripherals_wasm.c"] + harness.fake_for("cap_i2c") + harness.fake_for("cap_uart") + harness.fake_for("cap_reading") + interpreter
    includes = [harness.HOST / "shim", harness.HOST / "fakes", harness.CAPS / "cap_wasm" / "include",
            harness.CAPS / "cap_i2c" / "include", harness.CAPS / "cap_uart" / "include",
            harness.CAPS / "cap_reading" / "include", harness.READING / "include"] + wamr_includes
    objects, _ = harness.compile_all([(source, f"peripherals__{source.stem}") for source in sources], harness.base_flags(includes),
                                  work / "objects", "peripherals_wasm")
    driver = work / "peripherals_wasm"
    harness.link(objects, driver, extra=extra)
    print(harness.wasm_note("real"))
    return subprocess.run([str(driver), str(module)]).returncode


if __name__ == "__main__":
    sys.exit(main())
