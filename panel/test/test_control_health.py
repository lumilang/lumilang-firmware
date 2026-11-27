#!/usr/bin/env python3
"""Build and run test_control_health.c: ctrl_health() never cuts its line, at every buffer size, for the widest fields and a bench board.

    python3 panel/test/test_control_health.py [path to a ctrl_channel.c]    build and run (default: the panel's)

The function is cut out of ctrl_channel.c, which needs LVGL and the IDF to build whole. A line is valid JSON or false at every
size from 2 to 1900 bytes, on an esp32s3 and an esp32p4 build; at HEALTH's own buffer the bench board's line keeps its build, fault,
PSRAM figures and whole nvs object (display-fleet#4748, framebench's stored-state check). Exits non-zero on any miss.

@req DEV-12
@req DEV-56
"""
import json
import re
import sys
import tempfile
from pathlib import Path
from subprocess import run

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "plugin" / "host"))
from harness import CC  # noqa: E402

CUT = re.compile(r"static int64_t s_started_us;\n.*?\nbool ctrl_health\(char \*out, size_t \w+\)[^\n]*\n(?:\{.*?\n\}\n)?", re.S)
WEAK = re.compile(r"^__attribute__\(\(weak\)\).*\n", re.M)
BENCH_KEYS = ("build", "fault", "cpu", "psram", "psram_min", "nvs")
CHIPS = (("esp32s3", []), ("esp32p4", ["-DCONFIG_IDF_TARGET_ESP32P4=1"]))


def health(binary, mode, size):
    """The line ctrl_health() writes into `size` bytes, or None for false."""
    line = run([str(binary), mode, str(size)], capture_output=True, text=True, check=True).stdout.strip()
    return None if line == "FALSE" else line


def cut_sizes(binary, mode):
    """The buffer sizes whose line is not whole JSON or not shorter than the buffer, and the longest whole line."""
    cut, longest = [], 0
    for size in range(2, 1900):
        line = health(binary, mode, size)
        if line is None:
            continue
        try:
            json.loads(line)
            longest = max(longest, len(line))
        except ValueError:
            cut.append(size)
        if len(line) >= size:
            cut.append(size)
    return cut, longest


def bench_missing(binary, size):
    """The bench keys HEALTH's own buffer loses."""
    try:
        kept = json.loads(health(binary, "bench", size) or "")
    except ValueError:
        return ["(not JSON)"]
    return [key for key in BENCH_KEYS if key not in kept]


def main():
    source = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "panel" / "main" / "ctrl_channel.c")
    text = source.read_text()
    cut, buffer = CUT.search(text), re.search(r"#define HEALTH_LINE_MAX (\d+)", text) or re.search(r"char health_line\[(\d+)\];", text)
    if not cut or not buffer:
        print(f"test_control_health: ctrl_health() or HEALTH's buffer not found in {source}")
        return 1
    scratch = Path(tempfile.mkdtemp(prefix="control_health-"))
    (scratch / "cut_health.inc").write_text(WEAK.sub("", cut.group(0)))
    fails = 0
    for chip, flags in CHIPS:
        binary = scratch / f"test_control_health_{chip}"
        run([CC, "-Wall", "-Wextra", "-Werror", f"-I{scratch}", *flags, "-o", str(binary), str(Path(__file__).with_suffix(".c"))], check=True)
        for mode in ("widest", "bench"):
            sizes, longest = cut_sizes(binary, mode)
            fails += bool(sizes)
            print(f"FAIL {chip} {mode}: cut or overrun at {len(sizes)} buffer sizes, first {sizes[:5]}" if sizes else
                  f"  ok    {chip} {mode}: whole JSON or false at every size; the whole line is {longest} B")
        missing = bench_missing(binary, int(buffer[1]))
        fails += bool(missing)
        print(f"FAIL {chip} bench at HEALTH's {buffer[1]} B: missing {missing}" if missing else
              f"  ok    {chip} bench at HEALTH's {buffer[1]} B keeps {', '.join(BENCH_KEYS)}")
    print(f"test_control_health: {fails} failures")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
