#!/usr/bin/env python3
"""LumiLang's blend functions hold their instruction cost a pixel, on QEMU -icount.

    python3 panel/test/test_blend_cost.py [esp32s3|esp32c3 ...] [--no-build]

panel/test/blend_cost cuts the engine's blend functions out of lumilang_paint.inc and lumilang_poly_raster.inc (slice.py: verbatim, so a
renamed or removed function stops the build), builds them as the panel does (esp32s3 -O2, esp32c3 -Os) and counts the instructions
each takes a pixel on a 480 px row. A case fails past its ceiling in CEILINGS, or when its pixels differ from a one-pixel-at-a-time
mix. A ceiling sits 5 % over the worst of 24 runs on other random rows, far under what the defeated path took.

Row of flat background and four colours repeating: the memo path mixes a word once while it repeats. GCC -O2 on xtensa once
speculated both mixes of that loop every iteration, 34.3 instructions a pixel against 10.0.

@req UI-188
"""
import argparse
import glob
import os
import re
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from test_blend_pie import sh  # noqa: E402  - the IDF environment, as the PIE test runs it

# Instructions a pixel, per chip and case; past it the case fails. Each is 5 % over the worst of 24 runs on different random rows (QEMU -icount is
# exact, so the spread is the data's alone: flat 0, noise 0.16 on the S3 and 0.14 on the C3), rounded up to 0.1. The defeated loop took 34.7 on the S3.
CEILINGS = {
    "esp32s3": {"row_opacity_flat": 11.4, "row_opacity_noise": 28.2},
    "esp32c3": {"row_opacity_flat": 7.0, "row_opacity_noise": 25.9},
}
MACHINES = {"esp32s3": ("qemu-xtensa", "qemu-system-xtensa"), "esp32c3": ("qemu-riscv32", "qemu-system-riscv32")}


def qemu_bin(chip):
    folder, binary = MACHINES[chip]
    roots = (os.environ.get("IDF_TOOLS_PATH", os.path.expanduser("~/.espressif")), "/opt/esp")
    found = sorted(path for root in roots for path in glob.glob(f"{root}/tools/{folder}/*/qemu/bin/{binary}"))
    if not found:
        sys.exit(f"test_blend_cost: no {binary} (idf_tools.py install {folder})")
    return found[-1]


def build(chip, directory):
    process = sh(f"idf.py -C {HERE / 'blend_cost'} -B {directory} -DIDF_TARGET={chip} -DSDKCONFIG={directory}/sdkconfig build "
                 f"&& cd {directory} && esptool.py --chip {chip} merge_bin --fill-flash-size 4MB -o flash.bin @flash_args",
                 capture_output=True, text=True)
    if process.returncode:
        sys.exit(f"test_blend_cost: {chip} build failed\n{process.stdout[-3000:]}{process.stderr[-2000:]}")
    return directory / "flash.bin"


def run(chip, image):
    import subprocess
    process = subprocess.Popen([qemu_bin(chip), "-nographic", "-M", chip, "-icount", "shift=3,sleep=off", "-drive", f"file={image},if=mtd,format=raw",
                                "-serial", "mon:stdio"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True)
    lines = []
    try:
        for line in process.stdout:
            if line.startswith("@@COST"):
                lines.append(line.split())
            if line.startswith("@@COST done") or re.search(r"Guru Meditation|abort\(\)|panic", line):
                break
    finally:
        process.kill()
    return lines


def judge(chip, lines):
    """The failures: a case that did not run, differs from its reference, or costs past its ceiling."""
    measured = {line[1]: (int(line[2]) / int(line[3]), int(line[4])) for line in lines if len(line) == 5}
    if not any(line[1:] == ["done"] for line in lines):
        return [f"{chip}: the run did not finish"]
    failures = []
    for name, ceiling in CEILINGS[chip].items():
        if name not in measured:
            failures.append(f"{chip} {name}: not run")
            continue
        cost, bad = measured[name]
        print(f"{chip} {name}: {cost:.2f} instructions a pixel (ceiling {ceiling})")
        if bad:
            failures.append(f"{chip} {name}: {bad} of {name}'s runs differ from the one-pixel-at-a-time mix")
        if cost > ceiling:
            failures.append(f"{chip} {name}: {cost:.2f} instructions a pixel is past {ceiling}")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("chips", nargs="*", choices=list(CEILINGS), help="default: every chip")
    parser.add_argument("--no-build", action="store_true", help="reuse each chip's build under --build-dir")
    parser.add_argument("--build-dir", default=tempfile.gettempdir())
    args = parser.parse_args()
    if not os.environ.get("IDF_PATH"):
        sys.exit("test_blend_cost: IDF_PATH is not set")
    failures = []
    for chip in args.chips or list(CEILINGS):
        directory = Path(args.build_dir) / f"blend_cost_{chip}"
        image = directory / "flash.bin" if args.no_build else build(chip, directory)
        failures += judge(chip, run(chip, image))
    if failures:
        sys.exit("test_blend_cost: " + "\n".join(failures))
    print("test_blend_cost: every case inside its ceiling and identical to its reference")


if __name__ == "__main__":
    main()
