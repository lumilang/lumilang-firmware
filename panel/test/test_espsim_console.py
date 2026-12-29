#!/usr/bin/env python3
"""`espsim start` lets the guest run only once something reads its console, so a boot's first line is always in serial.log.

    python3 panel/test/test_espsim_console.py

No firmware and no QEMU: a stand-in emulator keeps the two rules of the real one that matter here. Its UART drops what the
guest prints while no client is connected (Espressif QEMU hw/char/esp32_uart.c, uart_transmit), and `wait=on` on the socket
holds the guest until one is. The guest prints @@READY at once, the worst case of a loaded machine.

@req LAB-31
"""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FAKE_QEMU = r'''#!/usr/bin/env python3
import re, socket, sys, time
arguments = " ".join(sys.argv)
def listen(path):
    server = socket.socket(socket.AF_UNIX)
    server.bind(path)
    server.listen(1)
    return server
serial = listen(re.search(r"id=ser0,path=([^,]+)", arguments)[1])
log = open(re.search(r"logfile=([^,]+)", arguments)[1], "wb", buffering=0)
client = None
if "wait=on" in arguments:
    client, _ = serial.accept()
qmp = listen(re.search(r"unix:([^,]+),server", arguments)[1])
serial.setblocking(False)
for line in [b"@@READY\n"] + [b"heartbeat\n"] * 600:
    if client is None:
        try:
            client, _ = serial.accept()
        except BlockingIOError:
            pass
    if client is not None:
        client.sendall(line)
        log.write(line)
    time.sleep(0.05)
'''


def main():
    with tempfile.TemporaryDirectory() as folder:
        tree = Path(folder)
        (tree / "panel/tools").mkdir(parents=True)
        (tree / "plugin").symlink_to(ROOT / "plugin")
        espsim = tree / "panel/tools/espsim.py"      # a copy, so its panel/.sim is not a running emulator's
        espsim.write_bytes((ROOT / "panel/tools/espsim.py").read_bytes())
        qemu, flash = tree / "qemu", tree / "flash.bin"
        qemu.write_text(FAKE_QEMU)
        qemu.chmod(0o755)
        flash.write_bytes(b"\xff")
        environment = dict(os.environ, SIM_DISPLAY="none", QEMU_BIN=str(qemu), SIM_FLASH=str(flash))
        serial_log = tree / "panel/.sim/serial.log"
        try:
            subprocess.run([sys.executable, str(espsim), "start"], env=environment, check=True, stdout=subprocess.DEVNULL)
            deadline = time.time() + 10
            while b"heartbeat" not in serial_log.read_bytes() and time.time() < deadline:
                time.sleep(0.05)
            said = serial_log.read_bytes()
        finally:
            subprocess.run([sys.executable, str(espsim), "stop"], env=environment, stdout=subprocess.DEVNULL)
    if not said.startswith(b"@@READY\n"):
        raise SystemExit(f"FAIL the console log misses the boot's first line: {said[:60]!r}")
    print("ok: espsim start keeps the boot's first console line")


if __name__ == "__main__":
    main()
