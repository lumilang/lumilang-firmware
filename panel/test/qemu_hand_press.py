#!/usr/bin/env python3
"""A tap that came over the control channel does not complete a step that changes where updates come from, on the booted panel.

Full lab (espsim boots the esp32c3 image):

    python3 panel/test/qemu_hand_press.py [--no-build]

The emulator's own taps count as a hand until HANDGATE 1 (a verb of the emulator build only, ctrl_channel.c); then a tap on the
Settings sheet's update-source row is refused and said (`@@VERBHAND`) and the row does not change, and with HANDGATE 0 the same
tap changes it. A row that changes nothing (the FPS graph's) keeps answering either way.

@req SEC-63
"""
import argparse
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
import espsim  # noqa: E402  - the emulator's own console helpers

fails = []
ESPSIM = [sys.executable, str(ROOT / "panel" / "tools" / "espsim.py")]   # the emulator's own tool, run as a program: no shell function needed
os.environ.setdefault("SIM_DISPLAY", "none")


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def say(line, wait_for, timeout=10.0):
    off = espsim.log_size()
    espsim.send(line)
    return espsim.wait_for(wait_for, off, timeout) or ""


def stored_wifi():
    """NVS `wifi` from the stopped emulator's flash, as {key: value}."""
    nvs = Path("/tmp/qemu_hand_press.nvs")
    nvs.write_bytes(espsim.FLASH_IMG.read_bytes()[espsim.NVS_OFF:espsim.NVS_OFF + espsim.NVS_LEN])
    tool = Path(os.environ["IDF_PATH"]) / "components/nvs_flash/nvs_partition_tool/nvs_tool.py"
    out = subprocess.run([sys.executable, str(tool), "-d", "minimal", str(nvs)], check=True, capture_output=True).stdout.decode()
    nvs.unlink()
    return {m[1]: m[2].rstrip("\0") for m in re.finditer(r"^\s*wifi:(\w+) = (.*)$", out, re.M)}


def click(widget, wait_for, timeout=10.0, finger=False):
    off = espsim.log_size()
    subprocess.run([*ESPSIM, "click", *(["--finger"] if finger else []), widget], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return espsim.wait_for(wait_for, off, timeout) or ""


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--no-build", action="store_true", help="boot the last build")
    a = ap.parse_args()
    if not a.no_build:
        subprocess.run([*ESPSIM, "build", "launcher"], check=True)
    subprocess.run([*ESPSIM, "stop"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run([*ESPSIM, "start"], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([*ESPSIM, "wait-boot", "--timeout", "180"], check=True, stdout=subprocess.DEVNULL)
    time.sleep(1)
    width, height = espsim.panel_size()
    say(f"SWIPE {width // 2} 1 {width // 2} {height * 3 // 4} 300", r"@@TAPEND|@@SWIPE|settings")   # the settings sheet
    say("SCROLLTO set_source", r"@@OK|@@ERR")

    said = say("HANDGATE 1", r"@@OK HANDGATE|@@ERR")
    check("@@OK HANDGATE 1" in said, f"the bench switches the gate on ({said.strip()[:60]!r})")
    said = click("set_source", r'@@VERBHAND|@@VERB \{"v":"sys.source"\}')
    check('@@VERBHAND {"v":"sys.source"' in said and '@@VERB {' not in said,
          f"a tap over the control channel on the update-source row is refused and said ({said.strip()[:100]!r})")
    said = click("set_source", r'@@VERBHAND|@@VERB \{"v":"sys.source"\}', finger=True)
    check('@@VERB {"v":"sys.source"}' in said and "@@VERBHAND" not in said,
          f"the emulator's finger on the same row goes through, with the gate on ({said.strip()[:100]!r})")
    click("set_source", r'@@VERB \{"v":"sys.source"\}', finger=True)   # and back
    said = click("set_fps", r'@@VERB \{"v":"sys.fps"\}|@@VERBHAND')
    check('@@VERB {"v":"sys.fps"}' in said, "a row that grants nothing still answers the same kind of tap")

    said = say("HANDGATE 0", r"@@OK HANDGATE|@@ERR")
    said = click("set_source", r'@@VERBHAND|@@VERB \{"v":"sys.source"\}')
    check('@@VERB {"v":"sys.source"}' in said and "@@VERBHAND" not in said, "with the gate off the emulator's tap changes the row, as every emulator test relies on")

    # The Wi-Fi form, last (a join restarts the panel). The field of a hidden network opens only to a finger, its name goes on only to a
    # finger, and the password's submit joins only for a finger; the network joined is the one the finger confirmed. The keyboard's keys
    # are read as taps, so they are pressed at their places.
    say("HANDGATE 1", r"@@OK HANDGATE|@@ERR")
    key = lambda x, y, finger: (say(f"FINGER {x} {y}", r"@@FINGEREND") if finger else
                                subprocess.run([*ESPSIM, "tap", str(x), str(y)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    JOIN = r'@@VERBHAND \{"v":"sys.wifi.join"|@@READY'
    click("set_wifi", r"@@W")
    said = click("picker_row_0", r'@@VERBHAND|@@VERB \{"v":"sys.wifi.other"\}')
    check('@@VERBHAND {"v":"sys.wifi.other"' in said, "a tap over the control channel does not open the field of a hidden network")
    click("picker_row_0", r"@@W", finger=True)
    click("wifi_name", r"@@W", finger=True); time.sleep(1)
    key(119, 78, True); time.sleep(1)
    off = espsim.log_size(); key(279, 170, False)
    said = espsim.wait_for(r'@@VERBHAND \{"v":"sys.wifi.name"|@@FEV \{"verb":"sys.wifi.name"', off, 8) or ""
    check("@@VERBHAND" in said, "a tap over the control channel does not send the name on")
    click("wifi_name", r"@@W", finger=True); time.sleep(1)
    key(279, 170, True); time.sleep(2)
    click("wifi_password", r"@@W", finger=True); time.sleep(1)
    off = espsim.log_size(); key(279, 170, False)
    said = espsim.wait_for(JOIN, off, 10.0) or ""
    check("@@VERBHAND" in said, f"a tap over the control channel on the password's submit is refused and said ({said.strip()[:60]!r})")
    click("wifi_password", r"@@W", finger=True); time.sleep(1)
    off = espsim.log_size(); key(279, 170, True)
    said = espsim.wait_for(JOIN, off, 30.0) or ""   # a join restarts the panel
    check("@@READY" in said and "@@VERBHAND" not in said, f"the finger on the same submit joins, and the panel restarts ({said.strip()[-40:]!r})")
    subprocess.run([*ESPSIM, "stop"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    stored = stored_wifi()
    check(stored.get("ssid") == "a", f"and the network stored is the one the finger confirmed ({stored.get('ssid')!r})")
    print(f"qemu_hand_press: {len(fails)} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
