#!/usr/bin/environment python3
"""The real panel image in QEMU against a recording broker, logging in as the shared account `admin`: no client
dials before the panel has its ident id, then every client id, will, subscription and publish of mqtt-link, the log
sink and lumilang-remote is under that id, and none under the account.

Full lab only (a NIC; the broker is this process, reached as 10.0.2.2):

    python3 panel/test/qemu_mqtt_id.py [--no-build] [--name SET]
    python3 panel/test/qemu_mqtt_id.py --expect-fail     # an image from before DEV-40 must fail this test

QEMU's link is open_eth and its clock SNTP's, so the key is made as on a first boot; glass is unverified.

@req DEV-40
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import espsim  # noqa: E402
from mqtt_recorder import Recorder, strays  # noqa: E402
from qemu_setup_door import check, fails, sim  # noqa: E402  - the same console helpers

ACCOUNT = "admin"
MADE = r"identity ([0-9a-f]{32}) \("


def build(name, port, plugins=("launcher", "mqtt-link", "lumilang-remote")):
    uri = f"mqtt://10.0.2.2:{port}"
    environment = {key: value for key, value in os.environ.items()
                   if not key.endswith(("MQTT_CA", "MQTT_LINK_CA", "MQTT_CN", "MQTT_LINK_CN", "BUILD_WINS"))}
    environment.update(PLUG_LINK="openeth", PANEL_SIM_BROKER="1", MQTT_LINK_URI=uri, MQTT_LINK_ID=ACCOUNT, MQTT_LINK_PASS="recorder",
                       PANEL_MQTT_URI=uri, PANEL_MQTT_USER=ACCOUNT, PANEL_MQTT_PASS="recorder")
    shutil.rmtree(ROOT / "panel" / "sets" / "esp32c3" / name, ignore_errors=True)   # CMake reads the environment once
    subprocess.run(["espsim", "build", *plugins, "--name", name], check=True, env=environment)


def judge(recorder, ident):
    """Every client id, login and topic the panel used, against the ident id."""
    topics = recorder.topics()
    print("  topics:", *topics, sep="\n    ")
    clients = sorted(client["client"] for client in recorder.clients)
    check(clients and set(clients) <= {ident, ident + "-log"}, f"every client id is the ident id or its -log ({clients})")
    check(all(client["user"] == ACCOUNT for client in recorder.clients), "and every login is the account, which names nothing")
    for leaf in ("up/announce", "up/log", "dn/ctrl", "dn/lumilang/doc"):
        check(f"disp/{ident}/{leaf}" in topics, f"disp/<ident>/{leaf} is dialled")
    outside = strays(recorder, ident)
    check(not outside, f"nothing is outside disp/<ident>/ ({outside[:4]})")
    check(not any(topic.startswith(f"disp/{ACCOUNT}/") for topic in topics), f"and nothing is under disp/{ACCOUNT}/")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    parser.add_argument("--name", default="mqttid")
    parser.add_argument("--expect-fail", action="store_true", help="exit 0 only if the image breaks the rule")
    args = parser.parse_args()
    recorder = Recorder(18830)
    recorder.start()
    if not args.no_build:
        build(args.name, recorder.port)
    sim("stop")
    espsim.blank_nvs()
    sim("restart")
    start = 0   # a start truncates the serial log
    made = None
    deadline = time.time() + 150
    early = []
    while time.time() < deadline and not made:
        made = re.search(MADE, espsim.log_since(start))
        if not made and recorder.clients:
            time.sleep(3)   # the log line trails the dial it enables
            made = re.search(MADE, espsim.log_since(start))
            early = [] if made else list(recorder.clients)   # a client that dialled with no name
            break
        time.sleep(0.5)
    check(not early, f"no client dials before the panel has its id (dialled: {[client['client'] for client in early]})")
    ident = made.group(1) if made else ""
    check(bool(ident), "the identity is made on this first boot")
    time.sleep(40)   # connect, announce, health, the first log lines, lumilang-remote's subscriptions
    judge(recorder, ident)
    sim("stop")
    recorder.stop()
    broken = bool(fails)
    print(f"qemu_mqtt_id: {'FAIL' if broken else 'ok'} ({len(fails)} failed)")
    return (0 if broken else 1) if args.expect_fail else (1 if broken else 0)


if __name__ == "__main__":
    sys.exit(main())
