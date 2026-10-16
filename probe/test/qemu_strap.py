#!/usr/bin/env python3
"""Boot the probe on QEMU's esp32s3 and drive strap pins over its console (DEC-161): `step` and `lamp` on GPIO 0 run, name
what a reset would cost and end their records, also when the lamp's question times out; flash, PSRAM and console pins stay
refused (19/20 are freed by UART0 input; the host backtest holds their refusal). QEMU has no pad model: a drive reads back
as failed, so the level after the release is not seen here; the host backtest holds the release edge.

    python3 probe/test/qemu_strap.py [--no-build]

@req HW-79
"""
import glob
import sys

sys.argv = [sys.argv[0], "esp32s3"] + [argument for argument in sys.argv[1:] if argument != "esp32s3"]
import qemu_fp  # noqa: E402  (the build and the console reader are its)

REFUSED = b"is reserved, held or not a GPIO"
# Pins that stay refused: flash 27, octal PSRAM 35, console UART0 43 and 44. Native USB 19/20 are freed once UART0 has input.
KEPT = [27, 35, 43, 44]


def wait_for(console, command, needle, seconds):
    return console.until(lambda output: needle in output.split(f"> {command}".encode())[-1], seconds)


def main():
    if "-h" in sys.argv or "--help" in sys.argv:
        print(__doc__.strip())
        return 0
    if "--no-build" not in sys.argv:
        qemu_fp.build()
    binaries = sorted(glob.glob("/opt/esp/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa"))
    if not binaries:
        sys.exit("qemu_strap: no qemu-system-xtensa")
    console = qemu_fp.Console([binaries[-1], "-nographic", "-M", "esp32s3", "-m", "4M", "-drive",
                               f"file={qemu_fp.BUILD_DIRECTORY}/flash.bin,if=mtd,format=raw", "-serial", "mon:stdio"])
    failures = []
    if not console.until(lambda output: b'"t":"state"' in output, 240):
        failures.append("the probe did not boot")

    def check(name, ok):
        print(("ok    " if ok else "FAIL  ") + name)
        if not ok:
            failures.append(name)

    command = "step pins=0:1 hold=50"
    console.send(command)
    wait_for(console, command, b'"t":"step"', 120)
    seen = console.out.split(f"> {command}".encode())[-1]
    check("a step on GPIO 0 names its consequence", b'"t":"caution","pin":0' in seen and b'"straps":[0]' in seen)
    check("a step on GPIO 0 releases it", b'"t":"released"' in seen and b'"t":"step"' in seen and b'"refused' not in seen)
    for pin in KEPT:
        command = f"step pins={pin}:1"
        console.send(command)
        wait_for(console, command, b'"pin":%d}' % pin, 60)
        seen = console.out.split(f"> {command}".encode())[-1]
        check(f"GPIO {pin} stays refused", REFUSED in seen and b'"t":"driving"' not in seen)
    command = "lamp pins=0:1 hold=1000"
    console.send(command)
    wait_for(console, command, b'"straps":[0]}', 180)
    seen = console.out.split(f"> {command}".encode())[-1]
    check("a lamp question that times out on GPIO 0 ends with the record and the straps list",
          b'"answer":null' in seen and b'"straps":[0]' in seen)
    console.send("observe")
    console.until(lambda output: b'"free":' in output.split(b"> observe")[-1], 120)
    seen = console.out.split(b"> observe")[-1]
    check("GPIO 0 is observed with its caution, not reserved", b'{"t":"observe","pin":0,"state":"' in seen and b'"caution":"BOOT strap' in seen)
    console.p.kill()
    if failures:
        print(console.out.decode(errors="replace")[-3000:])
    print(f"{len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
