#!/usr/bin/env python3
"""The two-slot update path in QEMU esp32s3 (the 16 MB A/B table), from an origin served on the lab's loopback.

    python3 panel/test/qemu_ota_https.py [--work DIR] [--no-build] [--only probation|refusals|lab|release|outage|cut]

One PANEL_SIM build (launcher, mqtt-link, the OpenCores NIC), unsigned, stamped as v1 to v4; NVS holds Wi-Fi
credentials and `ota/url`, so the bench watches the origin and probation needs it to answer. Proves (OTA-4, DEC-187):
an image whose origin answers is kept; one whose origin stays dark is rolled back at the bench's 150 s deadline,
tried again, and refused after three tries without a fourth download; a power cut on probation costs a try, and the
release is still kept. Then (OTA-2) a second build checking signatures, signed with a throwaway key made here and
without PSRAM (plugc signs no quad bench): an image signed by a second throwaway key, an unsigned one, one of an
older base version and a replayed key-A build numbered below the running one are each refused, and otadata and the
running slot stay byte for byte, so the next boot is the same image; an image key A signed then installs, the control
that the refusals were not of everything; with that image's build number kept in NVS, the older slot booted by hand
refuses a build numbered between the two. The signed bench's origin signs each manifest with key A (OTA-2): one
unsigned, one signed by key B and one changed after signing are each refused before parsing and nothing downloaded,
and the same offer signed then installs although every answer carried one ETag. Then (DEV-58) a build made as a lab
makes one, signed with a throwaway dev key that the origin's manifest names in its dev row while a throwaway release
key signs the manifest: it embeds the release key, installs a newer build and confirms it, and refuses a manifest the
dev key signed. Then (OTA-18) a release build, with no channel switch and no broker, finds the next build
in the install page's layout (firmware/firmware.json, written by mksite) under its firmware origin, takes it and keeps it (ota/url names that
default, since the bench watches only a named channel). Then (OTA-23) the origin answers 404 for v2's image three times while its manifest stays up, then
serves it: a download that never finished costs no try, so v2 is installed and kept, power cycles between the
failures included. Last (OTA-23) the origin cuts v2's image off a third of the way three times, then serves it whole:
the first cut restarts the panel into a boot that starts no app, and v2 is installed there and kept, no cut costing a
try. A tinylab or a full lab; OTA_HTTPS_PORT (default 8071) for a second tree's run beside it. Exit 0 when every check
passed.

@req OTA-4 @req OTA-1 @req OTA-2 @req DEV-58 @req OTA-18 @req OTA-23
"""
import argparse
import http.server
import json
import os
import re
import shutil
import socket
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
sys.path.insert(0, str(ROOT / "tools"))
import imagefacts  # noqa: E402  - signs a manifest as CI publishes it
import ota_signature  # noqa: E402
import releasecheck  # noqa: E402  - refuses a broker in the release build

PORT = int(os.environ.get("OTA_HTTPS_PORT", "8071"))   # another lets a second tree run beside this one
ORIGIN = f"http://10.0.2.2:{PORT}/"          # SLIRP's view of this pod
SET_NAME, SIGNED_SET, LAB_SET, RELEASE_SET = "otahttps", "otasigned", "otalab", "otarelease"
BUILD = ROOT / "panel" / "sets" / "esp32s3" / SET_NAME / "build"
SIGNED_BUILD = ROOT / "panel" / "sets" / "esp32s3" / SIGNED_SET / "build"
NVS_OFFSET, NVS_SIZE = 0x9000, 0x6000
OTADATA, OTA_0 = (0xF000, 0x2000), (0x20000, 0x300000)   # panel/partitions.csv
KEPT, ROLLED, REFUSED = "cancelling the rollback", "did not confirm in time", "refused: failed too often"
fails = []


def check(ok, what):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}", flush=True)
    if not ok:
        fails.append(what)


class Origin(http.server.SimpleHTTPRequestHandler):
    """The work directory, and firmware.json naming `offer`, signed with `key` (PEM) unless None; `dark` answers every
    manifest request 503; `fault` serves it unsigned, signed by `other`, or changed after signing; `rows` are its
    `images`. One ETag per offer. The next `missing` image requests answer 404; the `cut` ones after them stop a third
    of the way."""
    offer, dark, gets, key, other, fault, rows, missing, cut = None, False, {}, None, None, None, None, 0, 0

    def log_message(self, *args):
        pass

    def do_GET(self):
        name = self.path.lstrip("/")
        Origin.gets[name] = Origin.gets.get(name, 0) + 1
        if name != "firmware.json" and Origin.missing:
            Origin.missing -= 1
            return self.send_error(404)
        if name != "firmware.json" and Origin.cut:
            Origin.cut -= 1
            body = (Path(self.directory) / name).read_bytes()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body[:len(body) // 3])
            self.connection.shutdown(socket.SHUT_WR)   # the length promised, a third sent: a transfer cut off
            self.close_connection = True
            return None
        if name != "firmware.json":
            return super().do_GET()
        if Origin.dark or not Origin.offer:
            self.send_error(503)
            return
        tag = f'"{Origin.offer[1]}"'
        if self.headers.get("If-None-Match") == tag:
            self.send_response(304)
            self.send_header("ETag", tag)
            self.end_headers()
            return
        body = manifest_body({"version": Origin.offer[1], "url": Origin.offer[0].name, "target": "esp32s3",
                              **({"images": Origin.rows} if Origin.rows else {})})
        self.send_response(200)
        self.send_header("ETag", tag)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def manifest_body(manifest):
    """The manifest as mksite writes it, then spoiled as Origin.fault says."""
    body = json.dumps(manifest, separators=(",", ":")) + "\n"
    key = {None: Origin.key, "unsigned": None, "another key": Origin.other, "changed": Origin.key}[Origin.fault]
    if key:
        body += f"{imagefacts.SIGNATURE_LINE}{imagefacts.sign_bytes(body.encode(), key)}\n"
    if Origin.fault == "changed":
        body = body.replace('{"version"', '{ "version"', 1)
    return body.encode()


class Board(Panel):
    """qemu_python's esp32s3 with the NIC, on the flash file; `log` keeps every console line."""

    def running(self, timeout):
        """The version the watch says it is running, once it starts; None when it did not within `timeout` s."""
        line = self.wait(r"ota: running \S+, checking", timeout)
        return re.search(r"running (\S+),", line).group(1) if line else None

    def stop(self):
        self.process.kill()
        self.process.wait()


def bench_environment():
    """The caller's environment without a lab's broker, signing or panel settings: a broker session the bench reached
    would keep every image on probation, the dark origin's included."""
    return {name: value for name, value in os.environ.items() if not name.startswith(("PANEL_", "MQTT_", "PLUG_LINK"))}


def build(work):
    environment = dict(bench_environment(), PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=ORIGIN, PANEL_FIRMWARE_ORIGIN=ORIGIN,
                       PANEL_OTA_KEY="")
    subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                    "--name", SET_NAME], cwd=ROOT, env=environment, check=True)
    shutil.copy2(BUILD / "panel.bin", work / "panel.bin")


def signed_build(work, fresh):
    """The bench checking signatures, signed by plugc with throwaway key A (built when `fresh`); {name: PEM} for A and B."""
    keys = {}
    for name in ("a", "b"):
        keys[name] = work / f"throwaway-{name}.pem"
        if not keys[name].exists():
            subprocess.run(["openssl", "genrsa", "-out", str(keys[name]), "3072"], check=True, capture_output=True)
    environment = bench_environment()
    environment.update(PANEL_SIM="1", PANEL_PSRAM="0", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=ORIGIN, PANEL_FIRMWARE_ORIGIN=ORIGIN,
                       PANEL_OTA_KEY=keys["a"].read_text())
    if fresh:
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                        "--name", SIGNED_SET], cwd=ROOT, env=environment, check=True)
    shutil.copy2(SIGNED_BUILD / "panel.bin", work / "signed.bin")
    return keys


def sign(path, key):
    """`path` signed in place with the PEM at `key`, as plugc signs (secure boot v2, RSA-3072)."""
    unsigned = path.with_suffix(".unsigned")
    path.rename(unsigned)
    made = sh(f'espsecure.py sign_data --version 2 --keyfile "{key}" --output "{path}" "{unsigned}"', capture_output=True, text=True)
    unsigned.unlink()
    if made.returncode:
        sys.exit(f"qemu_ota_https: could not sign {path}\n{made.stdout[-1500:]}{made.stderr[-1500:]}")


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


def flash_image(work, first, build_directory=BUILD, ota_rows=None):
    """16 MB: the build's bootloader, table and blank otadata, `first` in ota_0, NVS with credentials and the `ota` rows (ota/url when None)."""
    flash = work / f"flash-{build_directory.parent.name}.bin"
    made = sh(f"cd {build_directory} && esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB -o {flash} @flash_args",
              capture_output=True, text=True)
    if made.returncode:
        sys.exit(f"qemu_ota_https: merge failed\n{made.stdout[-2000:]}{made.stderr[-2000:]}")
    rows = ["key,type,encoding,value", "wifi,namespace,,", "ssid,data,string,bench-net",
            "pass,data,string,not-a-password", "ota,namespace,,",
            *(ota_rows if ota_rows is not None else [f"url,data,string,{ORIGIN}firmware.json"])]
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


def region(flash, where):
    offset, size = where
    return flash.read_bytes()[offset:offset + size]


RUNNING_NUMBER = 200                                 # s1's build number; s5 is one past it


def stamped(source, path, version, number, key):
    """`source` copied to `path` as `version` with build `number`, signed with the PEM at `key` unless None."""
    shutil.copy2(source, path)
    plugc.stamp_version(path, version, number)
    if key:
        sign(path, key)
    return path, version


def refused(work, keys):
    print("4. signed by another key, unsigned, older, a replayed older build: each refused, otadata and the running slot untouched", flush=True)
    stem = (work / "signed.bin").read_bytes()[plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    rest = stem.split("+", 1)[1]
    Origin.key, Origin.other = keys["a"].read_text(), keys["b"].read_text()
    running, _ = stamped(work / "signed.bin", work / "app-s1.bin", f"{stem}.s1", RUNNING_NUMBER, keys["a"])
    later, replay = RUNNING_NUMBER + 1, "built before the newest image this panel ran"
    offers = []
    for name, version, key, number, why in (
            ("another key", f"{stem}.s2", keys["b"], later, "not signed by this panel's key"),
            ("no signature", f"{stem}.s3", None, later, "not signed by this panel's key"),
            ("an older version", f"0.0.1+{rest}.s4", keys["a"], later, "older than the running version"),
            ("a replayed older build", f"{stem}.s6", keys["a"], RUNNING_NUMBER - 100, replay)):
        path = work / f"app-{version.rsplit('.', 1)[1]}.bin"
        offers.append((name, stamped(work / "signed.bin", path, version, number, key), why))
    flash = flash_image(work, running, SIGNED_BUILD)
    board = Board(flash, psram=False)
    try:
        check(board.running(300) == f"{stem}.s1", "the signed bench boots s1 and starts the watch")
        for name, offer, why in offers:
            board.stop()                                 # the flash file is written through on exit
            before = region(flash, OTADATA), region(flash, OTA_0)
            board = Board(flash, psram=False)
            check(board.running(300) == f"{stem}.s1", f"{name}: s1 is running before the offer")
            Origin.offer = offer
            line = board.wait(rf"{re.escape(offer[1])} refused: ", 600)
            check(line is not None and why in line, f"{name}: refused ({line.split('refused: ')[1] if line else 'no refusal seen'})")
            board.stop()
            check((region(flash, OTADATA), region(flash, OTA_0)) == before, f"{name}: otadata and ota_0 are byte for byte what they were")
            board = Board(flash, psram=False)
            check(board.running(300) == f"{stem}.s1", f"{name}: the next boot is s1 again")
        print("5. and the same bench takes an image its own key signed, so the refusals above were not of everything", flush=True)
        before = region(flash, OTADATA)
        Origin.offer = stamped(work / "signed.bin", work / "app-s5.bin", f"{stem}.s5", later, keys["a"])
        check(installed(board, f"{stem}.s5") and board.wait(KEPT, 300) is not None, "s5, signed by key A and numbered later, installs and is kept")
        check(board.wait(rf"build floor raised to {later}\b", 60) is not None, f"and keeps {later} as its floor")
        board.stop()
        check(region(flash, OTADATA) != before, "and otadata changed, so the comparison above sees a write")
        print("6. the floor outlives the image: s1 booted again by hand refuses a build numbered between s1 and s5", flush=True)
        blob = bytearray(flash.read_bytes())
        blob[OTADATA[0]:sum(OTADATA)] = b"\xff" * OTADATA[1]   # blank otadata boots ota_0, s1; NVS keeps s5's number
        flash.write_bytes(blob)
        board = Board(flash, psram=False)
        check(board.running(300) == f"{stem}.s1", "blank otadata boots s1 from ota_0")
        Origin.offer = stamped(work / "signed.bin", work / "app-s7.bin", f"{stem}.s7", RUNNING_NUMBER, keys["a"])
        line = board.wait(rf"{re.escape(Origin.offer[1])} refused: ", 600)
        check(line is not None and replay in line, f"s7, numbered as s1 but below s5's kept floor, refused ({line.split('refused: ')[1] if line else 'no refusal seen'})")
        print("7. a manifest unsigned, signed by key B or changed after signing is refused before parsing; signed, it installs", flush=True)
        board.stop()
        Origin.offer = stamped(work / "signed.bin", work / "app-s8.bin", f"{stem}.s8", later + 1, keys["a"])
        board = Board(flash, psram=False)
        for fault, why in (("unsigned", "unsigned"), ("another key", "bad signature"), ("changed", "bad signature")):
            Origin.fault = fault
            check(board.wait(rf"manifest refused before parsing: {why}", 900) is not None, f"{fault}: refused before parsing ({why})")
        check(Origin.offer[0].name not in Origin.gets, "s8 was not downloaded while its manifest was refused")
        Origin.fault = None
        check(installed(board, f"{stem}.s8", 900), "signed, the same offer under the same ETag installs: no refused answer's ETag was kept")
    finally:
        board.stop()
        (work / "console-signed.log").write_text("\n".join(board.log) + "\n")


def lab_confirms(work, fresh):
    print("8. a lab's dev-signed build embeds the manifest's release key, so it installs a newer build and confirms it", flush=True)
    keys = {name: work / f"throwaway-lab-{name}.pem" for name in ("release", "dev")}
    for path in keys.values():
        if not path.exists():
            subprocess.run(["openssl", "genrsa", "-out", str(path), "3072"], check=True, capture_output=True)
    release, dev = (keys[name].read_text() for name in ("release", "dev"))
    marker = work / "release.bin"
    marker.write_bytes(b"\0" * 4096)
    sign(marker, keys["release"])
    Origin.key, Origin.fault = release, None
    Origin.rows = [{"key": "release", "digest": imagefacts.image_key(marker.read_bytes()), "url": marker.name},
                   {"key": "dev", "digest": ota_signature.pem_key_digest(dev), "url": marker.name}]
    Origin.offer = (marker, "0.0.0")
    lab_build = ROOT / "panel" / "sets" / "esp32s3" / LAB_SET
    if fresh:
        environment = bench_environment()
        environment.update(PANEL_SIM="1", PANEL_PSRAM="0", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=ORIGIN, PANEL_FIRMWARE_ORIGIN=ORIGIN, PANEL_OTA_KEY=dev,
                           LAB_NAME="otalab", PANEL_OTA_MANIFEST=f"http://127.0.0.1:{PORT}/firmware.json")
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                        "--name", LAB_SET], cwd=ROOT, env=environment, check=True)
    release_der = subprocess.run(["openssl", "rsa", "-RSAPublicKey_out", "-outform", "DER", "-in", str(keys["release"])],
                                 capture_output=True, check=True).stdout
    check((lab_build / "plug_verify_key.der").read_bytes() == release_der, "plugc embedded the release key, not the dev key it signed with")
    shutil.copy2(lab_build / "build" / "panel.bin", work / "lab.bin")
    stem = (work / "lab.bin").read_bytes()[plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    running, _ = stamped(work / "lab.bin", work / "app-l1.bin", f"{stem}.l1", RUNNING_NUMBER, keys["dev"])
    Origin.offer = stamped(work / "lab.bin", work / "app-l2.bin", f"{stem}.l2", RUNNING_NUMBER + 1, keys["dev"])
    Origin.rows[1]["url"] = Origin.offer[0].name
    flash = flash_image(work, running, lab_build / "build")
    board = Board(flash, psram=False)
    try:
        check(board.running(300) == f"{stem}.l1", "the lab bench boots l1 and starts the watch")
        check(installed(board, f"{stem}.l2", 900), "l1 verified the release-signed manifest, took its dev row and booted l2")
        check(board.wait(KEPT, 300) is not None, "l2 confirmed itself once the origin answered")
        print("9. the control: the same image refuses a manifest its own dev key signed", flush=True)
        Origin.key = dev
        Origin.offer = stamped(work / "lab.bin", work / "app-l3.bin", f"{stem}.l3", RUNNING_NUMBER + 2, keys["dev"])
        Origin.rows[1]["url"] = Origin.offer[0].name
        board.stop()                                 # a confirmed image checks hourly; its boot checks at once
        board = Board(flash, psram=False)
        check(board.running(300) == f"{stem}.l2", "l2 is still the image after a restart")
        check(board.wait(r"manifest refused before parsing: bad signature", 900) is not None, "a dev-signed manifest is refused")
        check(Origin.offer[0].name not in Origin.gets, "and l3 is not downloaded")
    finally:
        board.stop()
        (work / "console-lab.log").write_text("\n".join(board.log) + "\n")


def release_takes_next(work, fresh):
    print("10. a release build, no channel switch and no broker, takes the next build from the install page's firmware folder", flush=True)
    release_build = ROOT / "panel" / "sets" / "esp32s3" / RELEASE_SET / "build"
    if fresh:
        environment = {name: value for name, value in os.environ.items()
                       if not name.startswith(("PANEL_MQTT_", "MQTT_LINK_"))   # as lvbase.CREDENTIAL_ENVIRONMENT
                       and name not in ("MQTT_USERNAME", "MQTT_PASSWORD", "PANEL_OTA_DEV_KEY", "LAB_NAME", "PANEL_OTA_MANIFEST")}
        environment.update(PANEL_SIM="1", PANEL_PSRAM="quad", PLUG_LINK="openeth", PANEL_STORE_ORIGIN=f"{ORIGIN}store/",
                           PANEL_FIRMWARE_ORIGIN=f"{ORIGIN}install/", PANEL_UPDATE_CHANNEL="0", PANEL_OTA_KEY="", PANEL_RELEASE="1",
                           PLUG_BUILD_NUMBER=str(RUNNING_NUMBER))
        subprocess.run([sys.executable, "plugin/plugc.py", "--target", "esp32s3", "build", "launcher", "mqtt-link",
                        "--name", RELEASE_SET], cwd=ROOT, env=environment, check=True)
    shutil.copy2(release_build / "panel.bin", work / "release.bin")
    # A lab whose profile predates PANEL_RELEASE builds its broker in (lumilang-firmware#143).
    check(not releasecheck.image_findings([work / "release.bin"], []), "the release build holds no broker address")
    stem = (work / "release.bin").read_bytes()[plugc.VERSION_FIELD].split(b"\0")[0].decode().rsplit(".", 1)[0]
    running, _ = stamped(work / "release.bin", work / "app-r1.bin", f"{stem}.r1", RUNNING_NUMBER, None)
    firmware = work / "install" / "firmware"
    shutil.rmtree(firmware, ignore_errors=True)
    firmware.mkdir(parents=True)
    _, next_version = stamped(work / "release.bin", firmware / "panel-ota-esp32s3.bin", f"{stem}.r2", RUNNING_NUMBER + 1, None)
    imagefacts.ota_manifest(firmware)                 # the manifest exactly as the install page's build writes it
    Origin.offer, Origin.gets = None, {}
    # The bench starts its watch only for a named channel (bench_connection_start), so ota/url names the image's own default: this proves
    # the served path and the image's default string, not the default being read with nothing stored (that branch is manifest_url's).
    default = f"{ORIGIN}install/firmware/firmware.json"
    check(default.encode() + b"\0" in running.read_bytes(), "the release build's default manifest is its firmware origin's firmware/firmware.json")
    flash = flash_image(work, running, release_build, ota_rows=[f"url,data,string,{default}"])
    board = Board(flash)
    try:
        check(board.wait(r"mqtt-link: no broker", 300) is not None, "r1 has no broker of its own: mqtt-link does not start")
        # The broker the install page's setup writes (keep), as a person gives it; nothing listens there. On the bench mqtt-link
        # brings the NIC up, so without it the watch would never start.
        for line in ("keep set mqtt-link id bench-panel", "keep secret mqtt-link pass not-a-password", "keep set mqtt-link uri mqtt://10.0.2.2:9"):
            board.send(line)
            check(board.wait(r'"t":"keep".*"ok":true', 30) is not None, f"{line.split()[1]} {line.split()[3]} is kept")
        board.stop()
        board = Board(flash)
        check(board.running(300) == f"{stem}.r1", "with that broker r1 boots and starts the watch")
        check(installed(board, next_version, 900), "r1 read install/firmware/firmware.json, downloaded r2 and booted it")
        check({"install/firmware/firmware.json", "install/firmware/panel-ota-esp32s3.bin"} <= set(Origin.gets),
              "both came from the install page's firmware folder")
        check(board.wait(KEPT, 300) is not None, "r2 confirmed itself once the origin answered")
    finally:
        board.stop()
        (work / "console-release.log").write_text("\n".join(board.log) + "\n")


def first_version_flashed(work, fresh):
    """The stamped images, a flash holding v1, and v2's image name; the bench built when a lab's set pruning dropped it."""
    if fresh or not (BUILD / "flash_args").exists():   # a lab's set pruning drops it once the signed benches build
        build(work)
    elif not (work / "panel.bin").exists():
        shutil.copy2(BUILD / "panel.bin", work / "panel.bin")
    offers = images(work)
    return offers, flash_image(work, offers["v1"][0]), offers["v2"][0].name


def outage(work, fresh):
    print("10. the origin answers 404 for v2's image three times, then serves it: v2 is installed all the same", flush=True)
    offers, flash, name = first_version_flashed(work, fresh)
    Origin.offer, Origin.missing = offers["v2"], 3
    Origin.gets.pop(name, None)
    outcome, boots, log = None, 0, []
    while outcome is None and boots < 6:   # a board that goes quiet after a failure is powered off and on again
        boots += 1
        board = Board(flash)
        try:
            while outcome is None:
                line = board.wait(rf"installed - restarting|{REFUSED}|download refused|download did not finish", 150)
                if line is None:
                    break
                outcome = "installed" if "installed" in line else "refused" if "too often" in line else None
            if outcome == "installed":
                check(board.wait(KEPT, 400) is not None, "v2 is kept")
        finally:
            board.stop()
            log += board.log
    check(outcome == "installed", f"v2 was installed after {Origin.gets.get(name, 0)} image requests and {boots} power-ons "
                                  f"({outcome or 'nothing decided'})")
    if outcome == "refused":
        board = Board(flash)   # the refusal outlives a power cycle with the origin healthy
        board.wait(r"(?!)", 150)
        board.stop()
        log += board.log
        check(False, f"after another power cycle with the origin healthy: {Origin.gets.get(name, 0)} image requests, "
                     f"{sum('installed - restarting' in line for line in board.log)} installs")
    (work / "console-outage.log").write_text("\n".join(log) + "\n")


def cut_restarts(lines):
    """Checks that the first cut restarts the panel into the boot with no app; the number of cuts."""
    cut_line = "download did not finish - nothing was changed ("   # the report, not the restart line naming it
    first_cut = next((index for index, line in enumerate(lines) if cut_line in line), None)
    restart = next((index for index, line in enumerate(lines) if "restarting to receive" in line), None)
    quiet = restart is not None and any("receiving only: no app is started" in line for line in lines[restart:])
    cuts = sum(cut_line in line for line in lines)
    check(first_cut is not None and restart is not None and restart > first_cut and not any(
        cut_line in line for line in lines[first_cut + 1:restart]),
        f"the first cut restarts the panel to receive ({sum('restarting to receive' in line for line in lines)} restarts "
        f"after {cuts} cuts)")
    check(quiet, "and that boot starts no app")
    return cuts


def cut(work, fresh):
    print("11. the origin cuts v2's image off three times, then serves it whole: the panel restarts to receive it with no "
          "app started, and v2 is installed and kept", flush=True)
    offers, flash, name = first_version_flashed(work, fresh)
    Origin.offer, Origin.cut = offers["v2"], 3
    Origin.gets.pop(name, None)
    board = Board(flash)
    try:
        outcome = board.wait(rf"installed - restarting|{REFUSED}", 900)
        stayed = outcome is not None and "installed" in outcome and board.wait(KEPT, 400) is not None
    finally:
        board.stop()
        (work / "console-cut.log").write_text("\n".join(board.log) + "\n")
    cuts = cut_restarts(board.log)
    check(outcome is not None and "installed" in outcome,
          f"v2 is installed after {Origin.gets.get(name, 0)} image requests, {cuts} of them cut ({outcome or 'nothing decided'})")
    check(stayed, "and kept")


def serve(work, handler):
    """The directory `work`, made when missing, served on PORT through `handler`; the running server."""
    work.mkdir(parents=True, exist_ok=True)
    server = http.server.ThreadingHTTPServer(("0.0.0.0", PORT), lambda *arguments: handler(*arguments, directory=str(work)))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def probation(work, fresh):
    if fresh:
        build(work)
    elif not (work / "panel.bin").exists():
        shutil.copy2(BUILD / "panel.bin", work / "panel.bin")
    stamped = images(work)
    flash = flash_image(work, stamped["v1"][0])
    board = Board(flash)
    try:
        for step in (kept, dark, power_cut):
            board = step(board, stamped, flash)
    finally:
        board.stop()
        (work / "console.log").write_text("\n".join(board.log) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", default="/tmp/qemu_ota_https")
    parser.add_argument("--no-build", action="store_true", help="reuse the builds already in the set directories")
    parser.add_argument("--only", choices=("probation", "refusals", "lab", "release", "outage", "cut"), help="run one part")
    args = parser.parse_args()
    work = Path(args.work)
    server = serve(work, Origin)
    try:
        if args.only in (None, "probation"):
            probation(work, not args.no_build)
        if args.only in (None, "refusals"):
            Origin.offer, Origin.dark = None, False
            refused(work, signed_build(work, not args.no_build))
        if args.only in (None, "lab"):
            Origin.offer, Origin.dark = None, False
            lab_confirms(work, not args.no_build)
        if args.only in (None, "release"):
            Origin.offer, Origin.dark, Origin.key, Origin.fault, Origin.rows = None, False, None, None, None
            release_takes_next(work, not args.no_build)
        if args.only in (None, "outage"):
            Origin.offer, Origin.dark, Origin.key, Origin.fault, Origin.rows = None, False, None, None, None
            outage(work, not args.no_build and args.only == "outage")
        if args.only in (None, "cut"):
            Origin.offer, Origin.dark, Origin.key, Origin.fault, Origin.rows, Origin.missing = None, False, None, None, None, 0
            cut(work, not args.no_build and args.only == "cut")
    finally:
        server.shutdown()
    print(f"qemu ota https: {'FAILED ' + str(len(fails)) if fails else 'ok'}", flush=True)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
