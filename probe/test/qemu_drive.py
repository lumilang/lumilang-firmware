#!/usr/bin/env python3
"""Read the pads' drive registers while the probe has a panel's bus open, per bus, on QEMU's esp32s3, esp32c3 or esp32 (HW-8):
at `gentle` every output of the map is at 5 mA, at `firmware` at its reset strength, and once the panel is down each is back at that.

The registers are read from outside through QEMU's monitor, so this holds IDF's bus drivers (which must not touch a strength), the chips'
register layout and board_io_pad.h's table against each other. QEMU has no pad model and its SPI and LCD peripherals finish no transfer,
so the PROBE_QEMU image keeps both register blocks in RTC memory (probe/main/qemu/soc/reg_base.h), skips the read-back, asks for no yes and
stops before the controller's init: the host simulator holds those.
No QEMU runs an ESP32-P4.

    python3 probe/test/qemu_drive.py [esp32s3|esp32c3|esp32] [--no-build]

@req HW-8
"""
import json
import os
import re
import socket
import sys
import tempfile
import time

import qemu_fp  # its build, its console and the chip out of sys.argv

CHIP = qemu_fp.CHIP
MILLIAMPS = (5, 10, 20, 40)
SPI = "ctrl=ST7789 bus=spi w=170 h=320"
MAPS = {
    "esp32s3": {
        "spi": (["id=b " + SPI, "sig=17,8,-1,18,7,5,38"], [17, 8, 18, 7, 5], 8, 40),
        "qspi": (["id=b ctrl=SH8601 bus=qspi w=368 h=448", "sig=47,21,48,40,39,41,42,-1"], [47, 21, 48, 40, 39, 41, 42], 8, 40),
        "rgb": (["id=b ctrl=EK9716BD3 bus=rgb w=320 h=240 dw=16", "sig=41,40,39,42,2,-1,-1 data=15,7,6,5,4,9,46,3,8,16,1,14,21,47,48,45",
                 "rgb=20000000,48,40,40,1,31,13,8"], [41, 40, 39, 42, 15, 7, 6, 5, 4, 9, 46, 3, 8, 16, 1, 14, 21, 47, 48, 45], 16, 20),
        "i80": (["id=b ctrl=ST7789 bus=i80 w=170 h=320 dw=8", "sig=8,9,7,6,5,38,-1 data=39,40,41,42,45,46,47,48"],
                [8, 9, 7, 6, 5, 39, 40, 41, 42, 45, 46, 47, 48], 8, 20),
    },
    "esp32c3": {"spi": (["id=b " + SPI, "sig=6,7,-1,10,2,3,-1"], [6, 7, 10, 2, 3], 8, 40)},
    "esp32": {
        "spi": (["id=b " + SPI, "sig=18,23,-1,5,27,33,4"], [18, 23, 5, 27, 33], 8, 40),
        "i80": (["id=b ctrl=ST7789 bus=i80 w=170 h=320 dw=8", "sig=4,2,15,33,32,-1,-1 data=12,13,26,25,19,18,27,14"],
                [4, 2, 15, 33, 32, 12, 13, 26, 25, 19, 18, 27, 14], 8, 20),
    },
}
# The datasheets' reset strengths, written out here a second time so a slip in board_io_pad.h shows.
RESET = {"esp32s3": {17: 10, 18: 10, 19: 40, 20: 40}, "esp32c3": {2: 10, 3: 10, 4: 10, 5: 10, 18: 40, 19: 40}, "esp32": {}}[CHIP]
# ESP32: the IO_MUX offset of a digital pad, and for an RTC pad, whose strength is in RTC_IO instead, that register and the field's shift.
MUX_ESP32 = {5: 0x6C, 18: 0x70, 19: 0x74, 23: 0x8C}
RTC_ESP32 = {2: (0x9C, 29), 4: (0x94, 29), 12: (0xA8, 29), 13: (0xA4, 29), 14: (0xAC, 29), 15: (0xA0, 29), 25: (0x84, 30), 26: (0x88, 30),
             27: (0xB0, 29), 32: (0x8C, 25), 33: (0x8C, 30)}
SWAPPED = {"esp32s3": (17, 18), "esp32c3": (2, 3, 4, 5, 18, 19), "esp32": ()}[CHIP]   # on these pads the field's 1 is 20 mA and its 2 is 10
DRIVE_LINE = re.compile(rb'({"t":"driving","map".*})\r?\n')   # whole: the console arrives in pieces


class Monitor:
    """QEMU's machine protocol on a socket: one `xp` a register."""

    def __init__(self, path):
        for _ in range(100):
            if os.path.exists(path):
                break
            time.sleep(0.1)
        self.stream = socket.socket(socket.AF_UNIX)
        self.stream.connect(path)
        self.reader = self.stream.makefile("r")
        self.reader.readline()
        self.ask("qmp_capabilities")

    def ask(self, command, **arguments):
        self.stream.sendall((json.dumps({"execute": command, "arguments": arguments}) + "\n").encode())
        while True:
            answer = json.loads(self.reader.readline())
            if "return" in answer or "error" in answer:
                return answer.get("return")

    def word(self, address):
        text = self.ask("human-monitor-command", **{"command-line": f"xp /1wx {address:#x}"})
        return int(re.search(r":\s*(0x[0-9a-f]+)", text).group(1), 16)

def milliamps(monitor, gpio):
    if CHIP == "esp32" and gpio in RTC_ESP32:
        offset, shift = RTC_ESP32[gpio]
        address = 0x50001400 + offset
    elif CHIP == "esp32":
        address, shift = 0x50001000 + MUX_ESP32[gpio], 10
    else:
        address, shift = 0x50001004 + 4 * gpio, 10
    field = monitor.word(address) >> shift & 3
    return MILLIAMPS[{1: 2, 2: 1}.get(field, field) if gpio in SWAPPED else field]


def since(console, command):
    return console.out.split(f"> {command}".encode())[-1]


def pictures(bus, console, monitor, check):
    """One bus at both settings: its pads while it is open and after it closed."""
    words, pins, gentle_mhz, firmware_mhz = MAPS[CHIP][bus]
    reset = {pin: RESET.get(pin, 20) for pin in pins}
    for word in ["clear", *words]:
        console.send("lamp map " + word)
    for at, mhz, expected in (("gentle", gentle_mhz, dict.fromkeys(pins, 5)), ("firmware", firmware_mhz, reset)):
        command = f"draw stripes hold=3000 at={at}"
        console.send(command)
        if bus == "rgb" and at == "gentle":
            console.until(lambda _: b'"id":"rgb.go","seq"' in since(console, command), 60)   # asked once a run, before some 20 pins are driven
            console.send("go")
        console.until(lambda _: DRIVE_LINE.search(since(console, command)) or b'"t":"draw"' in since(console, command), 60)
        match = DRIVE_LINE.search(since(console, command))
        if not match:
            check(f"{bus} at {at}: the bus opens", False, since(console, command).decode(errors="replace")[-600:])
            continue
        # The driving line's own reading, by IDF from the registers, then the registers from outside: held for as long as the picture is.
        line = json.loads(match.group(1))
        reported = {pin: int(strength) for strength, listed in line["pads"].items() for pin in listed}
        check(f"{bus} at {at}: {mhz} MHz", line["at"] == at and line["pclk_hz"] == mhz * 1000000, line)
        check(f"{bus} at {at}: the pads as the probe reads them", {pin: reported.get(pin) for pin in pins} == expected, reported)
        seen = {pin: milliamps(monitor, pin) for pin in pins}
        check(f"{bus} at {at}: the pads' registers", seen == expected, seen)
        console.until(lambda _: b'"t":"draw"' in since(console, command), 60)
        seen = {pin: milliamps(monitor, pin) for pin in pins}
        check(f"{bus} after {at}: every pad at its reset strength", seen == reset, seen)


def main():
    if "-h" in sys.argv or "--help" in sys.argv:
        print(__doc__.strip())
        return 0
    if "--no-build" not in sys.argv:
        qemu_fp.build()
    socket_path = os.path.join(tempfile.mkdtemp(prefix="qemu-drive-"), "qmp")
    console = qemu_fp.Console(qemu_fp.command() + ["-qmp", f"unix:{socket_path},server=on,wait=off"])
    failures = []

    def check(name, ok, seen=""):
        print(("ok    " if ok else "FAIL  ") + name + ("" if ok else f": {seen}"))
        if not ok:
            failures.append(name)

    check("the probe boots", console.until(lambda output: b'"t":"state"' in output, 240))
    monitor = Monitor(socket_path)
    for bus in MAPS[CHIP]:
        pictures(bus, console, monitor, check)
    console.p.kill()
    if failures:
        print(console.out.decode(errors="replace")[-3000:])
    print(f"{len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
