#!/usr/bin/env python3
"""A panel with no internet route: it joins the LAN broker, shows its server's screen and checks for updates quietly (OTA-3).

    python3 panel/test/qemu_ota_offline.py [--work DIR] [--no-build] [--minutes N]

The esp32s3 bench (QEMU, the NIC, no PSRAM), following a public https manifest, on a SLIRP network with `restrict=on`: no DNS answer and no outside address, only this pod's broker through a
guest forward at 10.0.2.100. A retained document on dn/lumilang/doc stands for the server. Proves: (a) the panel boots,
joins the broker and draws the server's label; (b) with no route, the watch says `unreachable` once and logs nothing else about its
failed checks (their back-off is test_ota_rhythm.c's); (c) the same image with updates off (NVS ota/src =
off) sends none. Full lab (mosquitto, QEMU).
Exit 0 when every check passed.

@req OTA-3
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
import qemu_ota_https as bench  # noqa: E402  - flash_image, the NVS rows and check()
from qemu_ota_https import Board, check  # noqa: E402

MQTT_PORT = 18831
BROKER = "10.0.2.100"
FOLLOWED = "https://lumilang.ai/firmware/cvsfl/firmware/firmware.json"   # on the internet, which this run lacks
SET_NAME = "otaoffline"
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET_NAME / "build"
NETWORK = f"user,restrict=on,guestfwd=tcp:{BROKER}:{MQTT_PORT}-cmd:socat - TCP:127.0.0.1:{MQTT_PORT}"
DOCUMENT = {"lumilang": 1, "id": "offline", "root": {"type": "col", "id": "root", "width": "fill", "height": "fill",
            "children": [{"type": "label", "id": "server_says", "text": "served on the LAN"}]}}
ATTEMPT = re.compile(r"lumilang\.ai|HTTP_CLIENT|ota: (update page|manifest returned)")   # the check's own lines


def build(fresh):
    environment = bench.bench_environment()
    environment.update(PANEL_SIM="1", PANEL_PSRAM="0", PLUG_LINK="openeth", PANEL_TREE_DUMP="1",
                       PANEL_STORE_ORIGIN="https://lumilang.ai/firmware/q3wnp/", PANEL_FIRMWARE_ORIGIN="https://lumilang.ai/firmware/cvsfl/", PANEL_OTA_KEY="",
                       MQTT_LINK_URI=f"mqtt://{BROKER}:{MQTT_PORT}", MQTT_LINK_HEALTH_S="60", PANEL_SIM_BROKER="1")
    if fresh:
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "lumilang-remote",
                        "mqtt-link", "--name", SET_NAME], cwd=ROOT, env=environment, check=True)


def broker(work):
    config = work / "mosquitto.conf"
    config.write_text(f"listener {MQTT_PORT} 127.0.0.1\nallow_anonymous true\npersistence false\n")
    return subprocess.Popen([shutil.which("mosquitto") or "/usr/sbin/mosquitto", "-c", str(config)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def run(work, rows, minutes, label):
    """The console of one boot for `minutes`, and the identity the panel named."""
    flash = bench.flash_image(work, BUILD / "panel.bin", BUILD, ota_rows=rows)
    board = Board(flash, psram=False, network=NETWORK)
    try:
        board.wait(r"mqtt-link: identity \S+", 300)
        named = next((re.search(r"mqtt-link: identity (\S+)", line) for line in board.log if "mqtt-link: identity" in line), None)
        panel = named.group(1) if named else None
        if panel:
            for leaf, body in (("lumilang/doc", DOCUMENT), ("lumilang/state", {})):
                subprocess.run(["mosquitto_pub", "-p", str(MQTT_PORT), "-r", "-q", "1", "-t", f"disp/{panel}/dn/{leaf}",
                                "-m", json.dumps(body)], check=True)
        board.drain(minutes * 60)
        tree = board.tree()
    finally:
        (work / f"{label}-console.log").write_text("\n".join(board.log))
        board.stop()
    return board.log, panel, tree


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", type=Path, default=Path("/tmp/qemu_ota_offline"))
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--minutes", type=int, default=16)
    arguments = parser.parse_args()
    work = arguments.work
    work.mkdir(parents=True, exist_ok=True)
    build(not arguments.no_build)
    server = broker(work)
    started = time.monotonic()
    try:
        print("1. no route: the panel joins the LAN broker, shows the server's screen and asks the store quietly", flush=True)
        log, panel, tree = run(work, [f"url,data,string,{FOLLOWED}"], arguments.minutes, "online")
        check(panel is not None, f"the panel booted and named its identity ({panel})")
        check(any("server_says" in line for line in tree), "it draws the label of the document its server published")
        unreachable = sum("update page unreachable" in line for line in log)
        check(unreachable == 1, f"`unreachable` is said once in {arguments.minutes} minutes ({unreachable})")
        chatter = [line for line in log if ATTEMPT.search(line)]
        check(len(chatter) == 1, f"and no other line about a check: no esp-tls or HTTP client error ({len(chatter)} lines)")
        check(not any("Guru Meditation" in line or "abort()" in line for line in log), "no panic")
        print("2. the same image with updates off asks nothing", flush=True)
        log, panel, _ = run(work, [f"url,data,string,{FOLLOWED}", "src,data,string,off"], 6, "offline")
        check(panel is not None, "it booted and joined the broker")
        check(not [line for line in log if ATTEMPT.search(line)], "and in 6 minutes no request and no line about one")
    finally:
        server.terminate()
    print(f"{time.monotonic() - started:.0f} s; " + (f"{len(bench.fails)} failed" if bench.fails else "every check passed"), flush=True)
    return 1 if bench.fails else 0


if __name__ == "__main__":
    sys.exit(main())
