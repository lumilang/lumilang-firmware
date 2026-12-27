#!/usr/bin/env python3
"""The serial door end to end in QEMU: `keep` and `wifi` through the console,
then mqtt-link dialling the kept broker, a wrong password named on glass, and
a `setup` line's ssid=/pass= landing in NVS `wifi` without reaching the console,
and a partial `setup` long after boot surviving the restart.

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
import time
from pathlib import Path
from urllib.parse import quote

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402  - the emulator's own console helpers
from settings_pages import TILE, fact  # noqa: E402

NVS_OFF, NVS_LEN = espsim.NVS_OFF, espsim.NVS_LEN
# Whole lines: a pattern that matches mid-line reads the answer before it has all arrived.
ANNOUNCE, SETUP = r'"t":"panel".*\}', r'"t":"setup","stored".*\}'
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
    """What About this panel says of the server: the line the owner reads."""
    offset = espsim.log_size()
    sim("drag", "160", "1", "160", "200")
    espsim.wait_for(r'@@SETTINGS \{"open":true', offset, 10)
    sim("click", TILE["about"])
    tree = json.loads(subprocess.run(["espsim", "tree", "--json"], check=True,
                                     capture_output=True, text=True).stdout)
    return fact(tree, "Server")


def nvs_wifi():
    """NVS `wifi` from the stopped emulator's flash, as {key: value}."""
    nvs = Path("/tmp/qemu_setup_door.nvs")
    nvs.write_bytes(espsim.FLASH_IMG.read_bytes()[NVS_OFF:NVS_OFF + NVS_LEN])
    tool = Path(os.environ["IDF_PATH"]) / "components/nvs_flash/nvs_partition_tool/nvs_tool.py"
    out = subprocess.run([sys.executable, str(tool), "-d", "minimal", str(nvs)],
                         check=True, capture_output=True).stdout.decode()
    nvs.unlink()
    return {m[1]: m[2].rstrip("\0") for m in re.finditer(r"^\s*wifi:(\w+) = (.*)$", out, re.M)}


def wifi_by_setup():
    """WEB-16: ssid=/pass= on a setup line, then a setup line without them."""
    ssid, pw = 'Bench "5G" = caf\u00e9', 'pa ss=w%rd"9'
    base = "setup id=qemu ctrl=ST7789 bus=spi w=320 h=240 sig=1,2,3,4,5,6,7"
    start = espsim.log_size()
    said = door(f"{base} ssid={quote(ssid, safe='')} pass={quote(pw, safe='')}", SETUP)
    check('"stored":true' in said and '"wifi":"Bench%20%225G%22%20%3D%20caf%C3%A9"' in said,
          "a setup line with ssid= and pass= is stored, the ssid answered as one word")
    reboot_into(r"@@READY", 90)
    said = door(base, SETUP)
    check('"stored":true' in said and '"wifi":null' in said, "a setup line without them is stored too")
    reboot_into(r"@@READY", 90)
    check('"wifi":true' in door("id", ANNOUNCE), "and the board still knows a network")

    time.sleep(40)   # past the first-boot window; the door must still answer
    said = door("setup w=200 h=100", SETUP)
    check('"stored":true' in said and '"changed":"w h"' in said, "a partial setup long after boot is stored")
    reboot_into(r"@@READY", 90)
    said = door("id", ANNOUNCE)
    check('"id":"qemu"' in said and '"panel":"200x100"' in said,
          "and the restarted panel reads it back, the fields not named kept")
    log = espsim.log_since(start)
    check(pw not in log and quote(pw, safe="") not in log, "the Wi-Fi password never reached the console")
    sim("stop")
    return ssid, pw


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
                       env=dict(os.environ, PLUG_LINK="openeth", PANEL_SIM_BROKER="1"))
    espsim.blank_nvs()
    sim("restart")
    sim("wait-boot", "--timeout", "90")
    start = espsim.log_size()

    said = door("id", ANNOUNCE)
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
    check('"wifi":true' in door("id", ANNOUNCE), "and is kept across the restart")

    door("keep secret mqtt-link pass not-the-password", r'"t":"keep"')
    door("restart", r"restarting")
    boot = reboot_into(r"Connection refused, ", 90)
    check(re.search(r"Connection refused, not authorized", boot) is not None,
          "a wrong password is refused by the broker, in the words the page reads")
    link = link_on_glass()
    check(link == "broker refused: wrong username or password", f"and named on the glass (set_link: {link!r})")

    check(secret not in espsim.log_since(start), "the broker password never reached the console")
    ssid, pw = wifi_by_setup()
    kept = nvs_wifi()
    check(kept.get("ssid") == ssid and kept.get("pass") == pw,
          "NVS `wifi` holds the setup line's ssid and pass, decoded, after a later line without them")
    print(f"qemu setup door: {'FAILED ' + str(len(fails)) if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
