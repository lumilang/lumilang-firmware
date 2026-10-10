#!/usr/bin/env python3
"""up/announce, up/device and up/health off the emulator, then a setup line
over MQTT end to end: refused unapproved, refused for Wi-Fi, a strap and a
flash pin; stored and confirmed; reverted after three boots and after 300 s
without the broker; `setup restore` and dn/setup/restore.

Full lab only (a NIC, the lab's own broker identity, the operator credential):

    python3 panel/test/qemu_setup_mqtt.py [--no-build] [--skip-timer]

The broker is taken away from the emulator by taking its NIC's link down over
QMP; QEMU keeps it down across the guest's restarts. @req DEV-28 @req DEV-29
"""
import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "panel" / "tools"))
sys.path.insert(0, str(ROOT / "tools"))
import espsim    # noqa: E402
import otaflash  # noqa: E402

NVS_OFF, NVS_LEN = 0x9000, 0x6000
SET = ["launcher", "mqtt-link"]
BASE = "id=qemu ctrl=ST7789 bus=spi w=320 h=240 sig=1,2,3,4,5,6,7"
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


def sim(*args):
    subprocess.run(["espsim", *args], check=True, stdout=subprocess.DEVNULL)


def door(line, pattern=r'"t":"(setup|panel)".*\}', timeout=8.0):
    off = espsim.log_size()
    espsim.send(line)
    return espsim.wait_for(pattern, off, timeout) or ""


BOARD = None


def booted(off, secs=120):
    """@@READY after log offset `off`: a boot that began after it. Pumps the
    broker session meanwhile, or the broker drops it after 90 s."""
    end = time.time() + secs
    while time.time() < end:
        if espsim.wait_for(r"@@READY", off, 0.1):
            return True
        if BOARD:
            BOARD.pump(2)
    return False


def bridge(on):
    """The emulator's NIC link, up or down (QMP set_link): down, nothing reaches the broker, across restarts."""
    espsim.qmp("set_link", {"name": "open_eth.0", "up": on})


class Board:
    def __init__(self, dev):
        self.dev = dev
        self.c = otaflash.Conn(otaflash.env("MQTT_HOST"), int(os.environ.get("MQTT_PORT", "1883")),
                               otaflash.env("MQTT_USERNAME"), otaflash.env("MQTT_PASSWORD"), "qemu-setup-mqtt")
        self.c.subscribe(*(f"disp/{dev}/up/{t}" for t in ("announce", "device", "health", "setup", "ota", "status")))
        self.seen = []

    def pump(self, secs):
        end = time.time() + secs
        while time.time() < end:
            for topic, payload in self.c.pump(0.5):
                self.seen.append((topic.split("/", 2)[2], payload))

    def wait(self, leaf, test, secs, since=0):
        end = time.time() + secs
        while time.time() < end:
            for k, p in self.seen[since:]:
                if k == leaf and test(p):
                    return p
            self.pump(1.0)
        return None

    def send(self, leaf, payload=b""):
        mark = len(self.seen)
        self.c.publish(f"disp/{self.dev}/dn/{leaf}", payload, qos=1)
        return mark


def setup_answer(b, mark, key, secs=20):
    p = b.wait("up/setup", lambda p: key in p, secs, mark)
    return p or ""


def reports(b):
    # Part 1: what the panel says about itself.
    mark = len(b.seen)
    dv = b.wait("up/device", lambda p: True, 90, mark)
    an = b.wait("up/announce", lambda p: True, 30, mark)
    print("  announce:", an, "\n  device:  ", dv)
    d = json.loads(dv or "{}")
    check(d.get("v") == 1 and d.get("cfg") == "bench" and d["chip"]["target"] == "esp32c3"
          and d["display"]["bus"] == "virtual" and d["display"]["render"] == "rgb565" and d["mem"]["flash_kb"] > 0,
          f"up/device, retained, says what the emulator is made of ({len(dv or '')} B)")
    hl = b.wait("up/health", lambda p: "heap_int_min" in p, 90, mark)
    print("  health:  ", hl)
    check(hl and "lv_max" in hl and "\"fg\"" in hl, "up/health carries heap_int_min and lv_max after fg")


def gates(b, dev):
    # Part 2: the gates.
    mark = b.send("setup/line", b"w=200")
    check("not an approved development board" in setup_answer(b, mark, "stored"), "unapproved: refused")
    mark = b.send("ota/approve", dev.encode())
    check(b.wait("up/ota", lambda p: "approved" in p, 20, mark), "approved through dn/ota/approve")
    for line, why, what in ((b"w=200 ssid=Net pass=s3cretpw", "Wi-Fi over MQTT", "Wi-Fi refused"),
                            (b"tsda=9", "boot strap", "a new strap (C3 GPIO 9) refused"),
                            (b"tsda=13", "own flash bus", "a flash pin (C3 GPIO 13) refused"),
                            (b"bogus=1", "not a field", "a field setup does not take, refused")):
        mark = b.send("setup/line", line)
        said = setup_answer(b, mark, "stored")
        check(why in said and "s3cret" not in said, what)


def confirmed(b):
    # Stored, restarted, confirmed.
    off = espsim.log_size()
    mark = b.send("setup/line", b"w=200")
    said = setup_answer(b, mark, "stored")
    check('"stored":true' in said and '"changed":"w"' in said, "w=200 stored over MQTT")
    check(b.wait("up/setup", lambda p: '"confirmed":true' in p, 120, mark), "and confirmed once it reached the broker")
    booted(off)
    check('"panel":"200x240"' in door("id"), "the console reads it back")


def boots_revert(b):
    # Three boots without the broker: reverted on the fourth.
    off = espsim.log_size()
    mark = b.send("setup/line", b"w=100")
    check('"stored":true' in setup_answer(b, mark, "stored"), "w=100 stored over MQTT")
    bridge(False)
    for i in range(3):   # boots 1-3 of the trial, each restarted by hand, no broker
        check(booted(off), f"trial boot {i + 1}")
        off = espsim.log_size()
        door("restart", r"restarting", 5)
    reverted = espsim.wait_for(r"reverted: 3 boots", off, 120)
    check(bool(reverted), "the fourth boot without the broker reverts")
    off = espsim.log_size()
    check(booted(off), "and restarts")
    check('"panel":"200x240"' in door("id"), "back on w=200")
    bridge(True)
    check(b.wait("up/setup", lambda p: '"reverted":true' in p, 120, mark), "and says so on up/setup once reachable")


def timer_revert(b):
    off = espsim.log_size()
    mark = b.send("setup/line", b"w=150")
    check('"stored":true' in setup_answer(b, mark, "stored"), "w=150 stored over MQTT")
    bridge(False)
    booted(off)
    off = espsim.log_size()
    t0 = time.time()
    got = None
    while not got and time.time() - t0 < 420:   # pumped, so the broker keeps this session
        b.pump(5)
        got = espsim.wait_for(r"reverted: the broker was not reached within 300 s", off, 0.1)
    check(bool(got), f"no broker for 300 s: reverted ({time.time() - t0:.0f} s after boot)")
    off = espsim.log_size()
    booted(off)
    check('"panel":"200x240"' in door("id"), "back on w=200")
    bridge(True)
    check(b.wait("up/setup", lambda p: '"reverted":true' in p and "300 s" in p, 120, mark), "and says so")


def restores(b):
    # restore, both ways.
    off = espsim.log_size()
    said = door("setup restore", r'"restored".*\}')
    check('"restored":true' in said, "setup restore on the console")
    booted(off)
    b.pump(20)
    off = espsim.log_size()
    mark = b.send("setup/restore")
    check('"restored":true' in setup_answer(b, mark, "restored", 60), "dn/setup/restore")
    check(booted(off), "the panel came back up")
    print("  final:", door("id"))


def fresh(a, dev):
    """A board off the shelf: built, NVS blank, unapproved, a baseline from the console."""
    if not a.no_build:
        subprocess.run(["espsim", "build", *SET], check=True, env={**os.environ, "PLUG_LINK": "openeth"})
    flash = espsim.FLASH_IMG.read_bytes()
    espsim.FLASH_IMG.write_bytes(flash[:NVS_OFF] + b"\xff" * NVS_LEN + flash[NVS_OFF + NVS_LEN:])
    global BOARD
    b = BOARD = Board(dev)
    b.send("ota/revoke")
    sim("restart")
    sim("wait-boot", "--timeout", "120")
    bridge(True)
    off = espsim.log_size()
    check('"stored":true' in door("setup " + BASE, r'"t":"setup","stored".*\}'), "a baseline configuration from the console")
    check(booted(off), "and the panel restarts into it")
    return b


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--skip-timer", action="store_true", help="skip the 300 s revert (the boot-count one still runs)")
    a = ap.parse_args()
    dev = os.environ.get("PANEL_MQTT_USER") or sys.exit("qemu_setup_mqtt: needs a full lab's PANEL_MQTT_*")
    b = fresh(a, dev)
    reports(b)
    gates(b, dev)
    confirmed(b)
    boots_revert(b)
    if not a.skip_timer:
        timer_revert(b)
    restores(b)
    b.send("ota/revoke")
    sim("stop")
    print(f"qemu_setup_mqtt: {'FAILED ' + str(len(fails)) if fails else 'ok'}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
