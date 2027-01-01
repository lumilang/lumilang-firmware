#!/usr/bin/env python3
# @req PLG-104
# @req PLG-105
"""lumilang.i2c and lumilang.uart under the real MicroPython: peripherals_python.c runs peripherals_example.py through
cap_python onto the real cap_i2c and cap_uart over a mock SHT3x and a loopback port.

    python3 plugin/test/test_peripherals_python.py

Needs cap_python (PLG-102) with its hook for capabilities' `python_source`: genembed.py scans each, its build
compiles each, and python_vm.c lists i2c_python_module and uart_python_module as `lumilang.i2c` and
`lumilang.uart`. Without it this refuses with exit 2; it never passes on a tree that cannot run it.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CAPS = ROOT / "plugin" / "caps"
PYTHON = CAPS / "cap_python"
HOST = ROOT / "plugin" / "host"
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_cap_python import JSON_STREAM, harness  # noqa: E402


def main() -> int:
    if not (PYTHON / "genembed.py").exists() or "i2c_python_module" not in (PYTHON / "python_vm.c").read_text():
        print("test_peripherals_python: refused: cap_python with the python_source hook is not in this tree",
              file=sys.stderr)
        return 2
    made = subprocess.run([sys.executable, str(PYTHON / "genembed.py")], capture_output=True, text=True)
    if made.returncode:
        print(f"test_peripherals_python: no embed package: {made.stderr.strip()}", file=sys.stderr)
        return 2
    package = Path(made.stdout.strip())
    sanitizer_flags = ["-fsanitize=undefined", "-fno-sanitize-recover=undefined"] if os.environ.get("HOST_SANITIZE", "1") != "0" else []
    includes = [PYTHON / "port", package, PYTHON / "include", PYTHON, CAPS / "cap_i2c" / "include",
                CAPS / "cap_uart" / "include", HOST / "fakes", HOST / "shim", JSON_STREAM / "include", harness.lwjson_dir(), ROOT / "lumilang" / "engine", ROOT / "lumilang" / "include"]
    third_party = sorted((package / "py").glob("*.c")) + [package / "shared/runtime/gchelper_generic.c",
                                                          package / "port/mphalport.c"]
    ours = [PYTHON / "cap_python.c", PYTHON / "python_vm.c", PYTHON / "python_json.c", PYTHON / "python_math.c", *harness.NUMBER_HOST,
            JSON_STREAM / "json_stream.c", harness.lwjson_source(),
            CAPS / "cap_i2c" / "cap_i2c_python.c",
            CAPS / "cap_uart" / "cap_uart_python.c", CAPS / "cap_i2c" / "cap_i2c.c", CAPS / "cap_uart" / "cap_uart.c",
            HOST / "fakes" / "fake_cap_i2c.c", HOST / "fakes" / "fake_cap_uart.c",
            ROOT / "plugin" / "test" / "peripherals_python.c"]
    with tempfile.TemporaryDirectory() as out:
        objects = []
        for source in third_party + ours:
            strict = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror"] if source in ours else ["-w"]
            object_file = Path(out) / f"{source.parent.name}_{source.stem}.o"
            built = subprocess.run(["cc", "-std=gnu99", "-O1", "-g", *sanitizer_flags, *[f"-I{include}" for include in includes], *strict,
                                    "-c", str(source), "-o", str(object_file)], capture_output=True, text=True)
            if built.returncode:
                print(built.stderr, file=sys.stderr)
                return 1
            objects.append(str(object_file))
        binary = Path(out) / "peripherals_python"
        wraps = ["-Wl,--wrap=mp_compile,--wrap=mp_seq_multiply,--wrap=mp_cstack_check,--wrap=mp_obj_equal,--wrap=mp_unary_op,--wrap=mp_call_function_n_kw,--wrap=mp_call_method_n_kw,--wrap=m_malloc_maybe", "-Wl,--wrap=__assert_fail"]   # as CMakeLists.txt links cap_python
        linked = subprocess.run(["cc", *sanitizer_flags, "-o", str(binary), *objects, "-lm", *wraps], capture_output=True, text=True)
        if linked.returncode:
            print(linked.stderr, file=sys.stderr)
            return 1
        return subprocess.run([str(binary), str(ROOT / "plugin" / "test" / "peripherals_example.py")]).returncode


if __name__ == "__main__":
    sys.exit(main())
