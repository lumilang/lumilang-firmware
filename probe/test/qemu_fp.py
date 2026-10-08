#!/usr/bin/env python3
"""Boot the probe on QEMU's esp32s3 with quad PSRAM and keep its console, typed commands and
all, in probe/test/fp_runs/qemu-esp32s3.log, which test_fingerprint.py validates: the board
line (for its MAC), three `fingerprint pins` rescans and a `fingerprint all`. Built with
PROBE_QEMU=1 (probe/main/probe_qemu.c) and a quad PSRAM fragment; a lab has the toolchain and
QEMU, nothing is fetched.

    python3 probe/test/qemu_fp.py [--no-build]

@req HW-34
"""
import glob
import os
import select
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROBE = HERE.parent
B = Path("/tmp/probe-qemu-s3")
COMMANDS = ["board", "fingerprint pins", "fingerprint pins", "fingerprint pins", "fingerprint all"]


def sh(cmd, env=None):
    subprocess.run(["bash", "-c", f'. "$IDF_PATH/export.sh" >/dev/null 2>&1 && {cmd}'], check=True,
                   env={**os.environ, **(env or {})})


def build():
    B.mkdir(exist_ok=True)
    frag = B / "qemu.defaults"
    frag.write_text("CONFIG_SPIRAM_MODE_QUAD=y\nCONFIG_ESPTOOLPY_FLASHSIZE_4MB=y\n")
    sh(f"idf.py -C {PROBE} -B {B} -DIDF_TARGET=esp32s3 -DSDKCONFIG={B}/sdkconfig "
       f"'-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.esp32s3;{frag}' build "
       f">{B}/build.log 2>&1 || (tail -30 {B}/build.log; false)", {"PROBE_QEMU": "1"})
    sh(f"cd {B} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 4MB -o flash.bin @flash_args >/dev/null")


class Console:
    def __init__(self, args):
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.out = b""

    def until(self, test, sec):
        end = time.time() + sec
        while time.time() < end and not test(self.out):
            r, _, _ = select.select([self.p.stdout], [], [], 0.5)
            if r:
                chunk = os.read(self.p.stdout.fileno(), 65536)
                if not chunk:
                    return False
                self.out += chunk
        return test(self.out)

    def send(self, line):
        self.out += f"\n> {line}\n".encode()
        self.p.stdin.write(line.encode() + b"\n")
        self.p.stdin.flush()


def main():
    if "--no-build" not in sys.argv:
        build()
    q = sorted(glob.glob("/opt/esp/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa")
               + glob.glob(os.path.expanduser("~/.espressif/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa")))
    if not q:
        sys.exit("qemu_fp: no qemu-system-xtensa")
    c = Console([q[-1], "-nographic", "-M", "esp32s3", "-m", "4M",
                 "-drive", f"file={B}/flash.bin,if=mtd,format=raw", "-serial", "mon:stdio"])
    ok = c.until(lambda o: b'"t":"state"' in o, 240)
    for cmd in COMMANDS:
        n = c.out.count(b'{"t":"fp"')
        c.send(cmd)
        if cmd.startswith("fingerprint"):
            ok &= c.until(lambda o, n=n: o.count(b'{"t":"fp"') > n and o.endswith(b"\n"), 300)
        else:
            c.until(lambda o: b'"t":"board"' in o.split(b"> board")[-1], 30)
    c.p.kill()
    text = c.out.decode(errors="replace").replace("\r\n", "\n")
    # The record lines, the commands and the ROM's reset line; the IDF log names source paths.
    text = "\n".join(l for l in text.splitlines() if l.startswith(("{", "> ", "rst:", "@@"))) + "\n"
    out = HERE / "fp_runs" / "qemu-esp32s3.log"
    out.parent.mkdir(exist_ok=True)
    out.write_text(text)
    print("\n".join(line[:300] for line in text.splitlines() if line.startswith(('{"t":"fp"', '{"t":"board"'))))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
