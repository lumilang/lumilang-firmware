#!/usr/bin/env python3
"""Boot the probe on QEMU's esp32s3 (quad PSRAM), esp32c3 or esp32 and keep its console, typed
commands and all, in probe/test/fp_runs/qemu-<chip>.log, which test_fingerprint.py validates: the
board line, three `fingerprint pins` rescans, a `fingerprint all`, stage 2's I2C
sweep, one `i2cscan` and a `fingerprint i2c pairs=` (HW-80). Built with PROBE_QEMU=1
(probe/main/probe_qemu.c); a lab has the toolchain and QEMU, nothing is fetched.

    python3 probe/test/qemu_fp.py [esp32s3|esp32c3|esp32] [--no-build | --build-only]

--build-only writes /tmp/probe-qemu-<chip>/flash.bin and stops (tools/e2e_identify.py boots it itself).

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
CHIP = next((argument for argument in sys.argv[1:] if argument in ("esp32s3", "esp32c3", "esp32")), "esp32s3")
BUILD_DIRECTORY = Path("/tmp/probe-qemu-" + CHIP)
COMMANDS = ["board", "fingerprint pins", "fingerprint pins", "fingerprint pins", "fingerprint all", "i2c", "i2cscan 4 5",
            "fingerprint i2c pairs=4/5,13/14"]
# The record that ends each command that is not a fingerprint.
ENDS = {"board": b'"t":"board"', "i2c": b'"t":"i2c_sweep"', "i2cscan 4 5": b'"t":"i2cscan"'}


def sh(cmd, env=None):
    subprocess.run(["bash", "-c", f'. "$IDF_PATH/export.sh" >/dev/null 2>&1 && {cmd}'], check=True,
                   env={**os.environ, **(env or {})})


def build():
    BUILD_DIRECTORY.mkdir(exist_ok=True)
    fragment = BUILD_DIRECTORY / "qemu.defaults"
    fragment.write_text(("CONFIG_SPIRAM_MODE_QUAD=y\nCONFIG_ESP_CONSOLE_SECONDARY_NONE=y\n" if CHIP == "esp32s3" else "")   # v6.1.1's USB monitor spins in QEMU's BBPLL
                    + ("CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP=n\n" if CHIP == "esp32c3" else "")   # probe/main/qemu/soc/reg_base.h puts the pads there
                    + "CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y\n")
    defaults = "sdkconfig.defaults" + (";sdkconfig.defaults.esp32s3" if CHIP == "esp32s3" else "")
    # Configured by idf.py, built by ninja at four jobs: a lab shares its node's memory.
    sh(f"idf.py -C {PROBE} -B {BUILD_DIRECTORY} -DIDF_TARGET={CHIP} -DSDKCONFIG={BUILD_DIRECTORY}/sdkconfig "
       f"'-DSDKCONFIG_DEFAULTS={defaults};{fragment}' reconfigure >{BUILD_DIRECTORY}/build.log 2>&1 && "
       f"ninja -C {BUILD_DIRECTORY} -j4 >>{BUILD_DIRECTORY}/build.log 2>&1 || (tail -30 {BUILD_DIRECTORY}/build.log; false)", {"PROBE_QEMU": "1"})
    sh(f"cd {BUILD_DIRECTORY} && esptool.py --chip {CHIP} merge_bin -o flash.bin @flash_args "
       f"--flash-size 4MB --fill-flash-size 4MB >/dev/null")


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


def verdict(console, failures):
    """End the machine, show its last lines when something failed, and return main()'s exit code."""
    console.p.kill()
    if failures:
        print(console.out.decode(errors="replace")[-3000:])
    print(f"{len(failures)} failure(s)")
    return 1 if failures else 0


def command():
    """QEMU's own command line for the chip and the image build() made."""
    architecture = "riscv32" if CHIP == "esp32c3" else "xtensa"
    qemu_binaries = sorted(glob.glob(f"/opt/esp/tools/qemu-{architecture}/*/qemu/bin/qemu-system-{architecture}")
                           + glob.glob(os.path.expanduser(f"~/.espressif/tools/qemu-{architecture}/*/qemu/bin/qemu-system-{architecture}")))
    if not qemu_binaries:
        sys.exit(f"qemu_fp: no qemu-system-{architecture}")
    return [qemu_binaries[-1], "-nographic", "-M", CHIP, "-m", "4M", "-drive", f"file={BUILD_DIRECTORY}/flash.bin,if=mtd,format=raw",
            "-serial", "mon:stdio"]


def main():
    if "-h" in sys.argv or "--help" in sys.argv:
        print(__doc__.strip())
        return 0
    if "--no-build" not in sys.argv:
        build()
    if "--build-only" in sys.argv:
        return 0
    console = Console(command())
    ok = console.until(lambda output: b'"t":"state"' in output, 240)
    for cmd in COMMANDS:
        count = console.out.count(b'{"t":"fp"')
        console.send(cmd)
        if cmd.startswith("fingerprint"):
            ok &= console.until(lambda output, count=count: output.count(b'{"t":"fp"') > count and output.endswith(b"\n"), 300)
        else:
            console.until(lambda output, command=cmd: ENDS[command] in output.split(f"> {command}".encode())[-1], 120)
    console.p.kill()
    text = console.out.decode(errors="replace").replace("\r\n", "\n")
    # The record lines, the commands and the ROM's reset line; the IDF log names source paths.
    text = "\n".join(l for l in text.splitlines() if l.startswith(("{", "> ", "rst:", "@@"))) + "\n"
    out = HERE / "fp_runs" / f"qemu-{CHIP}.log"
    out.parent.mkdir(exist_ok=True)
    out.write_text(text)
    print("\n".join(line[:300] for line in text.splitlines() if line.startswith(('{"t":"fp"', '{"t":"board"'))))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
