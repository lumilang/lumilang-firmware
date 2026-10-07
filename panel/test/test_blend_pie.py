#!/usr/bin/env python3
"""The esp32s3 PIE blend kernels (panel/main/lvhook/lv_blend_pie.*) against LVGL's scalar loops, on QEMU esp32s3.

    python3 panel/test/test_blend_pie.py [--no-build]

panel/test/blend_pie draws 6000 random cases (fill, fill at an opacity, fill through a mask, RGB565 copy, lumilang's
span) twice, vectors on and off, over widths, row strides, buffer, mask and source alignments, opacities, masks and
backgrounds, and compares the whole buffer. Exits 1 on any differing pixel, a failed boot self-check, or a run that
did not finish. Needs IDF_PATH and Espressif's qemu-system-xtensa; prints the instructions each kernel took.

@req UI-95
"""
import argparse
import glob
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJ = HERE / "blend_pie"


def sh(cmd, **kw):
    return subprocess.run(["bash", "-c", f". \"$IDF_PATH/export.sh\" >/dev/null 2>&1 && {cmd}"], **kw)


def qemu_bin():
    roots = (os.environ.get("IDF_TOOLS_PATH", os.path.expanduser("~/.espressif")), "/opt/esp")
    found = sorted(p for r in roots for p in glob.glob(f"{r}/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa"))
    if not found:
        sys.exit("test_blend_pie: no qemu-system-xtensa (idf_tools.py install qemu-xtensa)")
    return found[-1]


def flash(b, build):
    if build:
        r = sh(f"idf.py -C {PROJ} -B {b} -DSDKCONFIG={b}/sdkconfig build", capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"test_blend_pie: build failed\n{r.stdout[-3000:]}{r.stderr[-2000:]}")
    out = b / "flash.bin"
    r = sh(f"cd {b} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 4MB -o {out} @flash_args",
           capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test_blend_pie: merge failed\n{r.stdout[-2000:]}{r.stderr[-2000:]}")
    return out


def run(qemu, image):
    """The board's console up to its verdict line (or a crash)."""
    p = subprocess.Popen([qemu, "-nographic", "-M", "esp32s3", "-icount", "shift=3,sleep=off",
                          "-drive", f"file={image},if=mtd,format=raw", "-serial", "mon:stdio"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True)
    out = []
    try:
        for line in p.stdout:
            out.append(line)
            if line.startswith("@@PIE"):
                print(line, end="")
            if line.startswith("@@PIE done") or re.search(r"Guru Meditation|abort\(\)|panic", line):
                break
    finally:
        p.kill()
    return "".join(out)


def verdict(text):
    done = re.search(r"^@@PIE done bad (\d+)", text, re.M)
    if not done:
        sys.exit("test_blend_pie: the run did not finish\n" + text[-2000:])
    if "@@PIE selfcheck ok" not in text:
        sys.exit("test_blend_pie: the boot self-check failed")
    kinds = re.findall(r"^@@PIE (\w+) cases (\d+) bad (\d+)", text, re.M)
    if len(kinds) != 5 or any(int(n) < 500 for _, n, _ in kinds):
        sys.exit(f"test_blend_pie: too few cases ran: {kinds}")
    if int(done[1]):
        sys.exit(f"test_blend_pie: {done[1]} cases differ from LVGL's scalar loops")
    print("test_blend_pie: all cases identical")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--build-dir", default=str(Path(tempfile.gettempdir()) / "blend_pie_build"))
    a = ap.parse_args()
    if not os.environ.get("IDF_PATH"):
        sys.exit("test_blend_pie: IDF_PATH is not set")
    qemu = qemu_bin()
    verdict(run(qemu, flash(Path(a.build_dir), not a.no_build)))


if __name__ == "__main__":
    main()
