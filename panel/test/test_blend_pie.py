#!/usr/bin/env python3
"""The esp32s3 PIE blend kernels (panel/main/lvhook/lv_blend_pie.*) against LVGL's scalar loops, on QEMU esp32s3.

    python3 panel/test/test_blend_pie.py [--full] [--build-dir DIR [--no-build]]

panel/test/blend_pie draws each kind (fill, fill at an opacity, fill through a mask, RGB565 copy, lumilang's span) at
every tail and kernel-step width, all 16 alignments and the edge opacities, then random cases from a fixed seed
(row strides, mask and source alignments, opacities, masks, backgrounds), twice, vectors on and off, and compares the
whole buffer. CI runs 400 cases (about a second); --full runs 6000 under -icount, so the instruction counts are exact
(about 40 s more): run it by hand after a kernel change. Exits 1 on any differing pixel, a failed boot self-check, or
a run that did not finish. Needs IDF_PATH and Espressif's qemu-system-xtensa; prints the instructions each kernel took.

@req UI-95
"""
import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJ = HERE / "blend_pie"


def sh(cmd, **kw):
    env = "" if shutil.which("idf.py") else ". \"$IDF_PATH/export.sh\" >/dev/null 2>&1 && "
    return subprocess.run(["bash", "-c", env + cmd], **kw)


def qemu_bin():
    roots = (os.environ.get("IDF_TOOLS_PATH", os.path.expanduser("~/.espressif")), "/opt/esp")
    found = sorted(p for r in roots for p in glob.glob(f"{r}/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa"))
    if not found:
        sys.exit("test_blend_pie: no qemu-system-xtensa (idf_tools.py install qemu-xtensa)")
    return found[-1]


def merge(b):
    """The build's parts as one 4 MB flash image QEMU boots."""
    out = b / "flash.bin"
    r = sh(f"cd {b} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 4MB -o {out} @flash_args",
           capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"{Path(sys.argv[0]).name}: merge failed\n{r.stdout[-2000:]}{r.stderr[-2000:]}")
    return out


def flash(b, build, cases):
    if build:
        command = f"idf.py -C {PROJ} -B {b} -DSDKCONFIG={b}/sdkconfig -DPIE_CASES={cases} build"
        result = sh(command, capture_output=True, text=True)
        # A sibling build fetching the same component into the shared cache reads as "corrupted" once; a real one fails twice.
        if result.returncode and "is corrupted" in result.stdout + result.stderr:
            result = sh(command, capture_output=True, text=True)
        if result.returncode:
            sys.exit(f"test_blend_pie: build failed\n{result.stdout[-3000:]}{result.stderr[-2000:]}")
    return merge(b)


def run(qemu, image, icount):
    """The board's console up to its verdict line (or a crash)."""
    # -icount makes the boot ~10 s and the instruction counts exact; without it they are within a few percent.
    p = subprocess.Popen([qemu, "-nographic", "-M", "esp32s3", *(["-icount", "shift=3,sleep=off"] if icount else []),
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


def verdict(text, cases):
    done = re.search(r"^@@PIE done bad (\d+)", text, re.M)
    if not done:
        sys.exit("test_blend_pie: the run did not finish\n" + text[-2000:])
    if "@@PIE selfcheck ok" not in text:
        sys.exit("test_blend_pie: the boot self-check failed")
    kinds = re.findall(r"^@@PIE (\w+) cases (\d+) bad (\d+)", text, re.M)
    if len(kinds) != 5 or sum(int(n) for _, n, _ in kinds) != cases or any(int(n) < cases // 8 for _, n, _ in kinds):
        sys.exit(f"test_blend_pie: too few cases ran: {kinds}")
    if int(done[1]):
        sys.exit(f"test_blend_pie: {done[1]} cases differ from LVGL's scalar loops")
    print("test_blend_pie: all cases identical")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--full", action="store_true", help="6000 cases instead of CI's 400, under -icount")
    ap.add_argument("--no-build", action="store_true", help="reuse --build-dir as built (its case count too)")
    # A fixed /tmp directory on a shared runner linked another checkout's stale objects (#4676: undefined lv_blend_pie_fill).
    ap.add_argument("--build-dir", help="build here and keep it (default: a fresh directory, removed after the run)")
    a = ap.parse_args()
    if not os.environ.get("IDF_PATH"):
        sys.exit("test_blend_pie: IDF_PATH is not set")
    if a.no_build and not a.build_dir:
        sys.exit("test_blend_pie: --no-build reuses a --build-dir")
    if a.build_dir:
        test(a, a.build_dir)
        return
    with tempfile.TemporaryDirectory(prefix="blend_pie_build-") as fresh:
        test(a, fresh)


def test(a, build_dir):
    qemu = qemu_bin()
    cases = 6000 if a.full else 400
    if a.no_build:   # the count the image was built with
        m = re.search(r"^PIE_CASES:\w+=(\d+)$", (Path(build_dir) / "CMakeCache.txt").read_text(), re.M)
        cases = int(m[1]) if m else cases
    verdict(run(qemu, flash(Path(build_dir), not a.no_build, cases), a.full), cases)


if __name__ == "__main__":
    main()
