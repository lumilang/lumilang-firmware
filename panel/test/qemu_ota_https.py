#!/usr/bin/env python3
"""The two-slot update path in QEMU esp32s3 (the 16 MB A/B table), from an origin served on the lab's loopback.

    python3 panel/test/qemu_ota_https.py [--work DIR] [--no-build]

One PANEL_SIM build (launcher, mqtt-link, the OpenCores NIC), unsigned, stamped as v1 to v4; NVS holds Wi-Fi
credentials and `ota/url`, so the bench watches the origin and probation needs it to answer. Proves (OTA-4, DEC-187):
an image whose origin answers is kept; one whose origin stays dark is rolled back at the bench's 150 s deadline,
tried again, and refused after three tries without a fourth download; a power cut on probation costs a try, and the
release is still kept. Full lab only (a NIC). Exit 0 when every check passed.

@req OTA-4 @req OTA-1
"""
import argparse
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "panel" / "test"))
sys.path.insert(0, str(ROOT / "plugin"))
from qemu_python import Panel  # noqa: E402  - the QEMU esp32s3 console harness
from test_blend_pie import sh  # noqa: E402
import plugc  # noqa: E402

PORT = 8071
ORIGIN = f"http://10.0.2.2:{PORT}/"          # SLIRP's view of this pod
SET_NAME = "otahttps"
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET_NAME / "build"
NVS_OFFSET, NVS_SIZE = 0x9000, 0x6000
OTA_0 = (0x20000, 0x300000)                       # panel/partitions.csv
KEPT, ROLLED, REFUSED = "cancelling the rollback", "did not confirm in time", "refused: failed too often"
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


class Origin(http.server.SimpleHTTPRequestHandler):
    """The work directory, and firmware.json naming `offer`; `dark` answers every manifest request 503."""
    offer, dark, gets = None, False, {}

    def log_message(self, *args):
        pass

    def do_GET(self):
        name = self.path.lstrip("/")
        Origin.gets[name] = Origin.gets.get(name, 0) + 1
        if name != "firmware.json":
            return super().do_GET()
        if Origin.dark or not Origin.offer:
            self.send_error(503)
            return
        body = json.dumps({"version": Origin.offer[1], "url": Origin.offer[0].name, "target": "esp32s3"}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Board(Panel):
    """qemu_python's esp32s3 with the NIC, on the flash file; `log` keeps every console line."""

    def running(self, timeout):
        """The version the watch says it is running, once it starts; None when it did not within `timeout` s."""
        line = self.wait(r"ota: running \S+, checking", timeout)
        return re.search(r"running (\S+),", line).group(1) if line else None

    def stop(self):
        self.process.kill()
        self.process.wait()


def build(work):
    environment = dict(os.environ, PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=ORIGIN,
                       PANEL_OTA_KEY="")
    subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                    "--name", SET_NAME], cwd=ROOT, env=environment, check=True)
    shutil.copy2(BUILD / "panel.bin", work / "panel.bin")


def images(work):
    """v1..v4: the one build, each with its own version stamped in. {name: (path, version)}"""
    stem = (work / "panel.bin").read_bytes()[plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    out = {}
    for name in ("v1", "v2", "v3", "v4"):
        path = work / f"app-{name}.bin"
        shutil.copy2(work / "panel.bin", path)
        plugc.stamp_version(path, f"{stem}.{name}")
        out[name] = (path, f"{stem}.{name}")
    return out


def flash_image(work, first):
    """16 MB: the build's bootloader, table and blank otadata, `first` in ota_0, NVS with credentials and ota/url."""
    flash = work / "flash.bin"
    made = sh(f"cd {BUILD} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB -o {flash} @flash_args",
              capture_output=True, text=True)
    if made.returncode:
        sys.exit(f"qemu_ota_https: merge failed\n{made.stdout[-2000:]}{made.stderr[-2000:]}")
    rows = ["key,type,encoding,value", "wifi,namespace,,", "ssid,data,string,bench-net",
            "pass,data,string,not-a-password", "ota,namespace,,", f"url,data,string,{ORIGIN}firmware.json"]
    (work / "nvs.csv").write_text("\n".join(rows) + "\n")
    generator = Path(os.environ["IDF_PATH"]) / "components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py"
    subprocess.run([sys.executable, str(generator), "generate", str(work / "nvs.csv"), str(work / "nvs.bin"),
                    hex(NVS_SIZE)], check=True, capture_output=True)
    blob = bytearray(flash.read_bytes())
    blob[NVS_OFFSET:NVS_OFFSET + NVS_SIZE] = (work / "nvs.bin").read_bytes()
    app = first.read_bytes()
    blob[OTA_0[0]:OTA_0[0] + OTA_0[1]] = app + b"\xff" * (OTA_0[1] - len(app))
    flash.write_bytes(blob)
    return flash


def installed(board, version, timeout=600):
    """Waits for `version` to be downloaded and booted; True when the watch then says it runs it."""
    return board.wait(r"installed - restarting", timeout) is not None and board.running(300) == version


def kept(board, images, flash):
    print("1. v1 installs v2 from its origin, and v2 is kept once the origin answers", flush=True)
    Origin.offer = images["v2"]
    check(board.running(300) == images["v1"][1], "a fresh flash boots v1 and starts the watch")
    check(installed(board, images["v2"][1]), "v1 fetched firmware.json, downloaded v2 and booted it")
    check(board.wait(KEPT, 300) is not None, "v2 confirmed itself once the origin answered")
    return board


def dark(board, images, flash):
    print("2. v3's origin is dark: rolled back at the deadline, tried again, refused after three tries", flush=True)
    Origin.offer = images["v3"]
    for attempt in range(1, 4):
        if not installed(board, images["v3"][1]):
            check(False, f"try {attempt}: v3 installed and booted")
            return board
        Origin.dark = True
        start = len(board.log)
        rolled = board.wait(ROLLED, 600)
        kept_meanwhile = any(KEPT in line for line in board.log[start:])
        back = board.running(300)
        Origin.dark = False
        check(rolled is not None and not kept_meanwhile and back == images["v2"][1],
              f"try {attempt}: v3 was not kept, rolled back on purpose at the deadline, and v2 came back")
    check(board.wait(REFUSED, 300) is not None, "the fourth sighting of v3 is refused, not downloaded")
    start = len(board.log)
    board.wait(r"(?!)", 90)                          # another watch pass sees v3 and leaves it
    downloads = Origin.gets.get(images["v3"][0].name)
    check(downloads == 3, f"v3 was downloaded three times ({downloads})")
    check(not any("installed - restarting" in line or "rst:" in line for line in board.log[start:]), "v2 keeps running")
    return board


def power_cut(board, images, flash):
    print("3. a power cut on v4's probation costs a try, and v4 is kept on the next", flush=True)
    Origin.offer = images["v4"]
    check(installed(board, images["v4"][1]), "v2 downloaded v4 and booted it")
    board.stop()                                     # the cut: QEMU killed on probation, the flash file as it was
    board = Board(flash)
    check(board.running(300) == images["v2"][1], "the bootloader returned to v2")
    check(installed(board, images["v4"][1]), "v2 tried v4 again")
    check(board.wait(KEPT, 300) is not None, "and v4 was kept")
    check(Origin.gets.get(images["v4"][0].name) == 2, "v4 cost two downloads, not the release")
    return board


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", default="/tmp/qemu_ota_https")
    parser.add_argument("--no-build", action="store_true", help="reuse the build already in the set directory")
    args = parser.parse_args()
    work = Path(args.work)
    work.mkdir(parents=True, exist_ok=True)
    if not args.no_build:
        build(work)
    elif not (work / "panel.bin").exists():
        shutil.copy2(BUILD / "panel.bin", work / "panel.bin")
    stamped = images(work)
    flash = flash_image(work, stamped["v1"][0])
    server = http.server.ThreadingHTTPServer(("0.0.0.0", PORT), lambda *arguments: Origin(*arguments, directory=str(work)))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    board = Board(flash)
    try:
        for step in (kept, dark, power_cut):
            board = step(board, stamped, flash)
    finally:
        board.stop()
        server.shutdown()
        (work / "console.log").write_text("\n".join(board.log) + "\n")
    print(f"qemu ota https: {'FAILED ' + str(len(fails)) if fails else 'ok'}", flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
