#!/usr/bin/env python3
"""The LVGL pool as an esp32s3 image makes it at boot, on QEMU esp32s3 (HW-55, HW-28).

    python3 panel/test/test_pool_s3.py [--no-build]

panel/test/pool_s3 is lv_init() and a fill of the pool in 1 KB blocks, built with the panel's own pool wiring
(main/lvhook/lv_pool.cmake) and LVGL patches. Three boots: the PSRAM tier with 8 MB of (quad) PSRAM must take the whole
40,960-byte pool from PSRAM and nothing from internal RAM; the same image with no PSRAM, 20,480 bytes from internal
RAM; an image without the tier, LVGL's static array as before. Exits 1 on any other figure. Needs IDF_PATH and
Espressif's qemu-system-xtensa.

@req HW-55
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from test_blend_pie import merge, qemu_bin, sh   # the same QEMU esp32s3 harness

HERE = Path(__file__).resolve().parent
PROJ = HERE / "pool_s3"
POOL = 40960      # CONFIG_LV_MEM_SIZE of the project: the PSRAM pool, and the ceiling TLSF is built for
SMALL = 20480     # lv_pool_alloc.c's internal fallback, the pool the 4 MB boards without PSRAM run (HW-32)
# Per boot: (image, QEMU PSRAM, where the pool is, its bytes, whether the heap of internal RAM pays for it: a static array is .bss).
BOOTS = (
    ("tier with PSRAM", "tier", True, "psram", POOL, False),
    ("tier without PSRAM", "tier", False, "internal", SMALL, True),
    ("no tier (a silicon without PSRAM)", "static", False, "internal", SMALL, False),
)
FRAGS = {"tier": ["sdkconfig.quad"], "static": ["sdkconfig.static"]}   # after sdkconfig.defaults


def image(build_dir, kind, build):
    """The merged flash of the project built as `kind`."""
    b = Path(build_dir) / kind
    if build:
        frags = ";".join(str(PROJ / f) for f in ["sdkconfig.defaults"] + FRAGS[kind])
        r = sh(f"idf.py -C {PROJ} -B {b} -DSDKCONFIG={b}/sdkconfig -DSDKCONFIG_DEFAULTS='{frags}' build",
               capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"test_pool_s3: build failed\n{r.stdout[-3000:]}{r.stderr[-2000:]}")
    return merge(b)


def boot(qemu, flash, psram):
    p = subprocess.Popen([qemu, "-nographic", "-M", "esp32s3", *(["-m", "8M"] if psram else []),
                          "-drive", f"file={flash},if=mtd,format=raw", "-serial", "mon:stdio"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True)
    out = []
    try:
        for line in p.stdout:
            out.append(line)
            if line.startswith("@@POOL done") or re.search(r"Guru Meditation|abort\(\)|panic", line):
                break
    finally:
        p.kill()
    return "".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-build", action="store_true", help="reuse --build-dir as built")
    ap.add_argument("--build-dir", default=str(Path(tempfile.gettempdir()) / "pool_s3_build"))
    a = ap.parse_args()
    if not os.environ.get("IDF_PATH"):
        sys.exit("test_pool_s3: IDF_PATH is not set")
    qemu, bad = qemu_bin(), 0
    for name, kind, psram, where, want, pays in BOOTS:
        text = boot(qemu, image(a.build_dir, kind, not a.no_build), psram)
        m = re.search(r"^@@POOL spiram (\d+) total (\d+) free (\d+) taken_internal (\d+) where (\w+) kb_blocks (\d+)",
                      text, re.M)
        if not m or "@@POOL done" not in text:
            sys.exit(f"test_pool_s3: {name}: no verdict\n{text[-1500:]}")
        spiram, total, free, internal, at, blocks = int(m[1]), int(m[2]), int(m[3]), int(m[4]), m[5], int(m[6])
        print(f"{name}: spiram {spiram}, pool {total} B in {at}, {internal} B taken from internal RAM, {blocks} KB blocks")
        ok = (at == where and (spiram > 0) == psram and want * 0.9 < total <= want
              and (want * 0.9 < internal < want + 8192 if pays else internal < 4096)
              and blocks >= want // 1024 * 0.8 and re.search(rf"^@@POOL emptied free {free}$", text, re.M))
        if not ok:
            print(f"test_pool_s3: {name}: expected {want} B in {where}, none leaked")
            bad += 1
    if bad:
        sys.exit(1)
    print("test_pool_s3: every pool as built")


if __name__ == "__main__":
    main()
