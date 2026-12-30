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


def run(espsim_source, verb_checks):
    """`verb_checks(start, serial_log, qemu_pid)` on a tree of its own, whose panel/.sim is not a running emulator's."""
    with tempfile.TemporaryDirectory() as folder:
        tree = Path(folder)
        (tree / "panel/tools").mkdir(parents=True)
        (tree / "plugin").symlink_to(ROOT / "plugin")
        espsim, qemu, flash = tree / "panel/tools/espsim.py", tree / "qemu", tree / "flash.bin"
        espsim.write_text(espsim_source)
        qemu.write_text(FAKE_QEMU)
        qemu.chmod(0o755)
        flash.write_bytes(b"\xff")
        environment = dict(os.environ, SIM_DISPLAY="none", QEMU_BIN=str(qemu), SIM_FLASH=str(flash))
        try:
            start = subprocess.run([sys.executable, str(espsim), "start"], env=environment, capture_output=True, text=True)
            verb_checks(start, tree / "panel/.sim/serial.log", qemu)
        finally:
            subprocess.run([sys.executable, str(espsim), "stop"], env=environment, stdout=subprocess.DEVNULL)


def first_line_kept(start, serial_log, _qemu):
    deadline = time.time() + 10
    while b"heartbeat" not in serial_log.read_bytes() and time.time() < deadline:
        time.sleep(0.05)
    said = serial_log.read_bytes()
    if start.returncode or not said.startswith(b"@@READY\n"):
        raise SystemExit(f"FAIL the console log misses the boot's first line: {said[:60]!r} {start.stderr}")


def no_reader_is_named(start, _serial_log, qemu):
    if start.returncode == 0 or "console reader" not in start.stderr:
        raise SystemExit(f"FAIL a start whose console reader never connects must fail and name it: {start.stderr!r}")
    if subprocess.run(["pgrep", "-f", str(qemu)], stdout=subprocess.DEVNULL).returncode == 0:
        raise SystemExit("FAIL the start that failed left its emulator running")


def main():
    source = (ROOT / "panel/tools/espsim.py").read_text()
    pump = "def cmd_pump(a):\n"
    if source.count(pump) != 1:
        raise SystemExit("test_espsim_console: espsim.py has no cmd_pump to break")
    run(source, first_line_kept)
    run(source.replace(pump, pump + "    return 1\n"), no_reader_is_named)
    print("ok: espsim start keeps the boot's first console line, and names a console reader that never connects")


if __name__ == "__main__":
    main()
