#!/usr/bin/env python3
"""The serial door end to end in QEMU: `keep` and `wifi` through the console,
then mqtt-link dialling the kept broker, and a wrong password named on glass.

Full lab only (a NIC and the lab's own broker identity, PANEL_MQTT_*):

    python3 panel/test/qemu_setup_door.py [--no-build]

@req WEB-16
@req DEV-16
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402  - the emulator's own console helpers

NVS_OFF, NVS_LEN = 0x9000, 0x6000
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        fails.append(what)


def sim(*args):
    subprocess.run(["espsim", *args], check=True, stdout=subprocess.DEVNULL)


def door(line, pattern, timeout=5.0):
    """Send one line; the console text after it once `pattern` shows, else ''."""
    off = espsim.log_size()
    espsim.send(line)
    return espsim.wait_for(pattern, off, timeout) or ""


def reboot_into(pattern, timeout):
    off = espsim.log_size()
    return espsim.wait_for(pattern, off, timeout) or ""


def link_on_glass():
    """The settings sheet's `control` row: the one the owner reads."""
    sim("drag", "160", "1", "160", "200")
    tree = json.loads(subprocess.run(["espsim", "tree", "--json"], check=True,
                                     capture_output=True, text=True).stdout)
    return next((w["text"] for w in tree if w.get("name") == "set_link"), None)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--no-build", action="store_true", help="boot the last build")
    a = ap.parse_args()
    uri, ident, secret = (os.environ.get(k) for k in
                          ("PANEL_MQTT_URI", "PANEL_MQTT_USER", "PANEL_MQTT_PASS"))
    if not (uri and ident and secret):
        sys.exit("qemu_setup_door: needs a full lab's PANEL_MQTT_* (lab skill)")
    if not a.no_build:
        subprocess.run(["espsim", "build", "launcher", "mqtt-link"], check=True,
                       env=dict(os.environ, PLUG_LINK="openeth"))
    img = bytearray(espsim.FLASH_IMG.read_bytes())
    img[NVS_OFF:NVS_OFF + NVS_LEN] = b"\xff" * NVS_LEN   # a board fresh off the shelf
    espsim.FLASH_IMG.write_bytes(img)
    sim("restart")
    sim("wait-boot", "--timeout", "90")
    start = espsim.log_size()

    said = door("id", r'"t":"panel"')
    check('"wifi":false' in said, "a fresh board announces no kept network")
    for how, key, value in (("set", "id", ident), ("secret", "pass", secret),
                            ("set", "uri", uri)):
        said = door(f"keep {how} mqtt-link {key} {value}", r'"t":"keep"')
        check('"ok":true' in said, f"keep {how} {key} is stored")
    check("ESP_ERR_NOT_ALLOWED" in door("keep get mqtt-link pass", r'"t":"keep"'),
          "the secret is not read back")

    said = door("wifi Bench%20Net pw", r'"t":"wifi"')
    check('"ssid":"Bench Net"' in said, "the %XX-escaped Wi-Fi name arrives whole")
    boot = reboot_into(r"@@MQTT \{\"up\":true", 90)
    check(f"broker from keep, id {ident}" in boot, "after the restart mqtt-link reads the kept broker")
    check('"up":true' in boot, "and is up on it (retained announce, DEV-18)")
    check('"wifi":true' in door("id", r'"t":"panel"'), "and is kept across the restart")

    door("keep secret mqtt-link pass not-the-password", r'"t":"keep"')
    door("restart", r"restarting")
    boot = reboot_into(r"Connection refused, ", 90)
    check(re.search(r"Connection refused, not authorized", boot) is not None,
          "a wrong password is refused by the broker, in the words the page reads")
    link = link_on_glass()
    check(link == "broker refused: wrong username or password", f"and named on the glass (set_link: {link!r})")

    check(secret not in espsim.log_since(start), "the broker password never reached the console")
    sim("stop")
    print(f"qemu setup door: {'FAILED ' + str(len(fails)) if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
