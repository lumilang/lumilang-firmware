#!/usr/bin/env python3
"""The pixel kernels (panel/main/pixel_kernels) against their scalar references, on QEMU esp32s3 (PIE) or esp32c3 (SWAR).

    python3 panel/test/test_vector_kernels.py [--target esp32s3|esp32c3] [--cases N] [--no-build]

panel/test/vector_kernels draws random rows (widths 1-480, every head alignment, coverage, opacities, dithers; a row the
vector body may not take falls back to the reference) with each body and its reference and compares the whole buffers.
-icount makes the counts exact. Exits 1 on any differing pixel or a run that did not finish.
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

PROJECT = Path(__file__).resolve().parent / "vector_kernels"


def sh(cmd, **kw):
    env = "" if shutil.which("idf.py") else ". \"$IDF_PATH/export.sh\" >/dev/null 2>&1 && "
    return subprocess.run(["bash", "-c", env + cmd], **kw)


def qemu_for(target):
    name, glob_part = ("qemu-xtensa", "qemu-system-xtensa") if target == "esp32s3" else ("qemu-riscv32", "qemu-system-riscv32")
    roots = (os.environ.get("IDF_TOOLS_PATH", os.path.expanduser("~/.espressif")), "/opt/esp")
    found = sorted(p for r in roots for p in glob.glob(f"{r}/tools/{name}/*/qemu/bin/{glob_part}"))
    if not found:
        sys.exit(f"test_vector_kernels: no {glob_part} (idf_tools.py install {name})")
    return found[-1]


def build(target, build_dir, cases):
    r = sh(f"idf.py -C {PROJECT} -B {build_dir} -DSDKCONFIG={build_dir}/sdkconfig -DIDF_TARGET={target} -DVECTOR_CASES={cases} -DSDKCONFIG_DEFAULTS=\"{PROJECT}/sdkconfig.defaults;{PROJECT}/sdkconfig.defaults.{target}\" build",
           capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test_vector_kernels: build failed\n{r.stdout[-3000:]}{r.stderr[-2000:]}")
    out = build_dir / "flash.bin"
    r = sh(f"cd {build_dir} && esptool.py --chip {target} merge_bin --fill-flash-size 4MB -o {out} @flash_args", capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test_vector_kernels: merge failed\n{r.stdout[-2000:]}{r.stderr[-2000:]}")
    return out


def run(target, image):
    machine = "esp32s3" if target == "esp32s3" else "esp32c3"
    drive = ["-drive", f"file={image},if=mtd,format=raw"]
    cmd = [qemu_for(target), "-nographic", "-M", machine, "-icount", "shift=3,sleep=off", *drive, "-serial", "mon:stdio"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True)
    out = []
    try:
        for line in p.stdout:
            out.append(line)
            if line.startswith("@@VECTOR"):
                print(line, end="")
            if line.startswith("@@VECTOR done") or re.search(r"Guru Meditation|abort\(\)|panic", line):
                break
    finally:
        try:
            p.kill()
        except PermissionError:
            pass
    return "".join(out)


def glass(target, build_dir, port):
    """The image on a board at `port` (the P4 has no emulator here), the console read until the verdict; cycles, not instructions."""
    if not port:
        sys.exit("test_vector_kernels: esp32p4 has no emulator: pass --port of the board")
    import serial   # pyserial, an IDF dependency
    flash = sh(f"cd {build_dir} && esptool.py --chip {target} -p {port} write_flash @flash_args", capture_output=True, text=True)
    if flash.returncode:
        sys.exit(f"test_vector_kernels: flash failed\n{flash.stdout[-1500:]}{flash.stderr[-1500:]}")
    lines = []
    with serial.Serial(port, 115200, timeout=30) as console:
        while True:
            line = console.readline().decode(errors="replace")
            if not line:
                break
            lines.append(line)
            if line.startswith("@@VECTOR"):
                print(line, end="")
            if line.startswith("@@VECTOR done"):
                break
    return "".join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--target", default="esp32s3", choices=("esp32s3", "esp32c3", "esp32p4"))
    ap.add_argument("--cases", type=int, default=400)
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--port", help="esp32p4 only: the serial port of the board; flashes the image and reads the verdict from it")
    ap.add_argument("--build-dir", default=None)
    a = ap.parse_args()
    if not os.environ.get("IDF_PATH"):
        sys.exit("test_vector_kernels: IDF_PATH is not set")
    build_dir = Path(a.build_dir or Path(tempfile.gettempdir()) / f"vector_kernels_{a.target}")
    image = build_dir / "flash.bin" if a.no_build else build(a.target, build_dir, a.cases)   # esp32p4: one command, `... --target esp32p4 --port /dev/ttyACM0`
    text = glass(a.target, build_dir, a.port) if a.target == "esp32p4" else run(a.target, image)
    done = re.search(r"^@@VECTOR done bad (\d+)", text, re.M)
    if not done:
        sys.exit("test_vector_kernels: the run did not finish\n" + text[-2000:])
    if int(done[1]):
        sys.exit(f"test_vector_kernels: {done[1]} cases differ from the references")
    print("test_vector_kernels: all cases identical")


if __name__ == "__main__":
    main()
