#!/usr/bin/env python3
"""The whole panel image prints no password with every log line of ESP-IDF compiled in and turned on.

    python3 panel/test/qemu_no_secret_printed.py [--no-build]

Builds the emulator's panel with panel/sdkconfig.debug (PANEL_DEBUG_LOGS=1), boots it on QEMU esp32c3, turns every tag to
verbose at the console (`DEBUG verbose`) and then does what a setup does with marked passwords: a setup line, `wifi`, a kept
broker, a broker of this script's own that refuses the login and then takes it, a change, a restart, `keep`, `id`, `ident`,
`help`, forgetting it. No four characters of a password may stand in the console, in any encoding. The run shows first that
the level is on: debug lines of ESP-IDF are seen. QEMU has no Wi-Fi radio: the closed Wi-Fi driver's own lines are not heard here.

Runs in a tinylab: no broker and no network needed. CI's scheduled run runs it.

@req SEC-60
"""
import argparse
import os
import re
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path
from urllib.parse import quote

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "tools"))
sys.path.insert(0, str(ROOT / "panel" / "test"))
import espsim  # noqa: E402  - the emulator's own console helpers
from secretforms import door_lines, leaked  # noqa: E402

os.environ.setdefault("SIM_DISPLAY", "none")   # headless: the CI image has no X server and nothing here reads a pixel

BROKER_PORT = 18930
WIFI, NEXT_WIFI, LOGIN = 'Zq"7K%x9 Wv=Hj', "Gf2PsVb8Nc3RtYm6Dk5LwQz1XgTjFhBnSrCvMpJkWdGqKzVxHyRfTbNmLsKdJgH", "Rt5YhN8uJmK3wEdC"
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


class Broker(threading.Thread):
    """Reads one MQTT CONNECT per connection and answers it: refused while `refusing`, taken after."""

    def __init__(self):
        super().__init__(daemon=True)
        self.refusing, self.passwords, self.taken = True, [], 0
        self.server = socket.create_server(("0.0.0.0", BROKER_PORT))

    def run(self):
        while True:
            connection, _ = self.server.accept()
            try:
                connection.settimeout(20)
                self.passwords.append(connection.recv(2048))
                connection.sendall(b"\x20\x02\x00" + (b"\x05" if self.refusing else b"\x00"))
                self.taken += not self.refusing
                while not self.refusing and connection.recv(2048):
                    pass
            except OSError:
                pass
            connection.close()


def said(line, wait=1.5):
    offset = espsim.log_size()
    espsim.send(line)
    time.sleep(wait)
    return espsim.log_since(offset)


def booted(offset, seconds=150):
    return bool(espsim.wait_for(r"@@READY", offset, seconds))


def restart(line):
    offset = espsim.log_size()
    espsim.send(line)
    up = booted(offset)
    said("DEBUG verbose")
    return up


def until(test, seconds):
    end = time.time() + seconds
    while time.time() < end and not test():
        time.sleep(1)
    return test()


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    if not parser.parse_args().no_build:
        subprocess.run([sys.executable, str(ROOT / "panel/tools/espsim.py"), "build", "launcher", "mqtt-link"], check=True,
                       env=dict(os.environ, PLUG_LINK="openeth", PANEL_DEBUG_LOGS="1"))
    broker = Broker()
    broker.start()
    espsim.blank_nvs()
    subprocess.run([sys.executable, str(ROOT / "panel/tools/espsim.py"), "restart"], check=True, stdout=subprocess.DEVNULL)
    check(booted(0), "the image boots")
    said("DEBUG verbose")
    for line in ("keep set mqtt-link id bench-account", f"keep secret mqtt-link pass {LOGIN}", f"keep set mqtt-link uri mqtt://10.0.2.2:{BROKER_PORT}"):
        check('"ok":true' in said(line), f"{line.split()[1]} {line.split()[3]} is stored")
    check(restart(f"setup id=qemu ctrl=ST7789 bus=spi w=320 h=240 sig=1,2,3,4,5,6,7 ssid=Bench pass={quote(WIFI, safe='')}"), "a setup line with a password is stored and restarts")
    check(until(lambda: any(LOGIN.encode() in packet for packet in broker.passwords), 120), "the broker is offered the kept password and refuses it")
    broker.refusing = False
    check(restart("restart") and until(lambda: broker.taken > 0, 180), "and takes it after a restart")
    check(restart(f"wifi Bench%20Two {NEXT_WIFI}"), "a changed password is stored and restarts")
    word = quote(WIFI, safe="")
    for line in door_lines(WIFI):
        restarts = line.startswith(("wifi Bench", "setup id=qemu ctrl", "setup restore")) or line in (f"setup ssid=Net pass={word}", "ident reset")
        if not restarts:
            said(line, 0.15)
    said("wifi forget", 3)

    log = espsim.log_since(0)
    check(len(re.findall(r"(?m)^(?:\x1b\[[0-9;]*m)?[DV] \(\d+\) ", log)) > 100, "every log level was on: ESP-IDF's debug lines are in the console")
    for what, secret in (("Wi-Fi password", WIFI), ("changed Wi-Fi password", NEXT_WIFI), ("broker password", LOGIN)):
        piece = leaked(log, secret)
        line = next((row for row in log.splitlines() if piece and piece in row), "")
        check(not piece, f"no four characters of the {what} in {len(log)} bytes of console" + (f": {piece!r} in {line[:300]}" if piece else ""))
    subprocess.run([sys.executable, str(ROOT / "panel/tools/espsim.py"), "stop"], stdout=subprocess.DEVNULL)
    print(f"qemu no secret printed: {'FAILED ' + str(len(fails)) if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
