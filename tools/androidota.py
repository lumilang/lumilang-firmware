#!/usr/bin/env python3
"""Send the dev Android app an APK over the broker, for its update card's "Last OTA copy". @req APP-22

    androidota.py PHONE_ID panel-dev.apk [--chunk 32768] [--watch SECONDS]
    androidota.py PHONE_ID --clear

PHONE_ID is the phone's ident (its retained disp/<id>/up/announce). The APK's manifest panel-dev.json, which mkapk.py
writes beside it, gives its versionCode, name, size and hash; they are checked against the file. The APK goes up as one
retained manifest and retained chunks under disp/<id>/dn/apk/ (a 4-byte offset, then the data, the boards' layout);
the phone fetches them four at a time, keeps one verified copy and tells up/apk/state. This clears them once the phone
holds the APK. Install is the person's tap on the update card.

Refused before any byte is sent, with no override: the phone has said nothing in up/apk/state (nothing could confirm
what it takes); the APK is not signed or its signer is not the phone's `signer`; its versionCode is not above what is
installed or already held; it is over 256 MiB; apksigner is missing. Credentials are otaflash's: MQTT_HOST, MQTT_PORT,
MQTT_USERNAME, MQTT_PASSWORD, the `server` account, which already writes disp/+/dn/#. None is printed. The phone's own
account must hold its ident (labctl ident bind). A sender that stops leaves the chunks retained: --clear removes them.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import zipfile
from argparse import Namespace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import otaflash  # noqa: E402

LARGEST_BYTES = 256 << 20
CHUNK_LARGEST = 32768          # android_apk_receive.h's ANDROID_APK_CHUNK_MAX
STATE_SECONDS = 10
SIGNER_LINE = re.compile(r"certificate SHA-256 digest: ([0-9a-f]{64})")
UPDATE_ASSET = "assets/update.txt"


def android_home():
    return Path(os.environ.get("ANDROID_HOME_DIR", "/workspace/.andk"))


def apksigner_path():
    """The SDK's apksigner (ANDROID_HOME_DIR as mkapk.py has it), else the one on PATH, else None."""
    found = sorted((android_home() / "sdk" / "build-tools").glob("*/apksigner"))
    return str(found[-1]) if found else shutil.which("apksigner")


def apksigner_environment():
    """The environment with mkapk.py's JDK first on PATH: apksigner is a script that runs `java`."""
    development_kit = Path(os.environ.get("JAVA_HOME", android_home() / "jdk"))
    return dict(os.environ, JAVA_HOME=str(development_kit), PATH="%s%s%s" % (development_kit / "bin", os.pathsep, os.environ.get("PATH", "")))


def update_refusal(path):
    """Why the app installed from this APK would look for no update, or None."""
    with zipfile.ZipFile(path) as archive:
        line = archive.read(UPDATE_ASSET).decode("utf-8", "replace").strip() if UPDATE_ASSET in archive.namelist() else ""
    if line.startswith("https://"):
        return None
    return ("refused: %s carries no %s with an https:// folder, so the phone would stop looking for updates once it is "
            "installed. Build it with APK_UPDATE_URL set to the channel's folder (android/README.md, APK_UPDATE_URL)"
            % (path.name, UPDATE_ASSET))


def apk_facts(path, apksigner):
    """(facts, refusal): the APK's manifest fields checked against the file, and its signer from apksigner."""
    blob = path.read_bytes()
    sidecar = path.with_suffix(".json")
    try:
        said = json.loads(sidecar.read_text())
        facts = {"versionCode": int(said["versionCode"]), "versionName": str(said["versionName"])}
    except (OSError, ValueError, KeyError, TypeError):
        return None, "refused: %s is missing or is not mkapk.py's manifest" % sidecar.name
    facts.update(size=len(blob), sha256=hashlib.sha256(blob).hexdigest(), blob=blob)
    if said.get("size") != facts["size"] or said.get("sha256") != facts["sha256"]:
        return None, "refused: %s does not describe this file (size or SHA-256)" % sidecar.name
    if facts["size"] > LARGEST_BYTES:
        return None, "refused: %d bytes is over the %d the phone takes" % (facts["size"], LARGEST_BYTES)
    why = update_refusal(path)
    if why:
        return None, why
    if not apksigner:
        return None, "refused: apksigner is missing (ANDROID_HOME_DIR/sdk/build-tools or PATH), so the signer cannot be read"
    ran = subprocess.run([apksigner, "verify", "--print-certs", str(path)], capture_output=True, text=True,
                         env=apksigner_environment())
    found = SIGNER_LINE.findall(ran.stdout)
    if ran.returncode or len(found) != 1:
        said = (ran.stderr.strip().splitlines() or ["no message"])[-1]
        return None, "refused: apksigner does not find exactly one valid signer in %s (it said: %s)" % (path.name, said)
    facts["signer"] = found[0]
    return facts, None


def refusal(facts, state):
    """Why this APK must not be sent to a phone that said `state` (up/apk/state), or None."""
    if not state:
        return "refused: the phone has said nothing in up/apk/state, so nothing could confirm it took the APK"
    if facts["signer"] != state.get("signer"):
        return "refused: the APK's signer is not the one the phone reports (an update over it would be refused by Android)"
    if facts["versionCode"] <= max(state.get("installed", 0), state.get("held", 0)):
        return "refused: versionCode %d is not above the phone's installed %s and held %s" % (
            facts["versionCode"], state.get("installed"), state.get("held"))
    return None


def manifest_bytes(facts, chunk):
    fields = {"versionCode": facts["versionCode"], "versionName": facts["versionName"], "size": facts["size"],
              "sha256": facts["sha256"], "chunk": chunk, "chunks": -(-facts["size"] // chunk), "signer": facts["signer"]}
    return json.dumps(fields, separators=(",", ":")).encode()


class Phone:
    """What the broker holds of one phone's APK topics, kept as it arrives."""

    def __init__(self, connection, ident):
        self.connection, self.state, self.manifest = connection, None, None
        self.prefix = "disp/%s/dn/apk/" % ident
        self.state_topic = "disp/%s/up/apk/state" % ident
        connection.subscribe(self.state_topic, self.prefix + "manifest")

    def see(self, message):
        topic, payload = message[0], message[1]
        try:
            value = json.loads(payload) if payload else None
        except ValueError:
            value = None
        if topic == self.state_topic:
            self.state = value
        elif topic == self.prefix + "manifest":
            self.manifest = value

    def listen(self, seconds):
        # pump returns at the first packet, often the SUBACK that comes before the retained state
        end = time.time() + seconds
        while (left := end - time.time()) > 0:
            for message in self.connection.pump(min(left, 1.0), flags=True):
                self.see(message)

    def clear(self, chunks):
        """The manifest and `chunks` chunks gone from the broker, the manifest first so no phone starts on a half."""
        for name in ["manifest"] + [str(number) for number in range(chunks)]:
            if not self.connection.publish(self.prefix + name, b"", wait=30, retain=True, sink=self.see):
                print("androidota: the broker did not clear %s%s" % (self.prefix, name), flush=True)
                return False
        return True


def send(phone, facts, chunk, timeout):
    """Manifest cleared, chunks left, manifest left: a phone sees a manifest only once every chunk is there."""
    old = phone.manifest.get("chunks", 0) if isinstance(phone.manifest, dict) else 0
    if not phone.clear(max(old, 0)):
        return False
    manifest = manifest_bytes(facts, chunk)
    count = json.loads(manifest)["chunks"]
    arguments = Namespace(chain_chunk=chunk, timeout=timeout)
    if not otaflash.leave_chunks(arguments, phone.connection, facts["blob"], phone.prefix, count, phone.see):
        return False
    return phone.connection.publish(phone.prefix + "manifest", manifest, wait=timeout, retain=True, sink=phone.see)


def confirm(phone, code, seconds):
    """True once the phone says it holds `code`; prints its progress as it fetches."""
    end, last = time.time() + seconds, None
    while time.time() < end:
        phone.listen(1.0)
        state = phone.state or {}
        if state.get("held") == code:
            print("the phone holds versionCode %d; tap Install on its update card (source: Last OTA copy)" % code, flush=True)
            return True
        shown = (state.get("have"), state.get("of"), state.get("waiting"))
        if shown != last and state.get("of"):
            print("the phone has %s of %s chunks%s" % (shown[0], shown[1], (", waiting for chunk %s" % shown[2]) if shown[2] is not None else ""),
                  flush=True)
            last = shown
    return False


def parse_arguments(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0], epilog=__doc__.split("\n\n", 1)[1],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("phone", help="the phone's ident")
    parser.add_argument("apk", nargs="?", type=Path, help="panel-dev.apk, with panel-dev.json beside it")
    parser.add_argument("--chunk", type=int, default=CHUNK_LARGEST, help="data bytes per chunk (default and largest 32768)")
    parser.add_argument("--clear", action="store_true", help="remove the retained manifest and chunks, send nothing")
    parser.add_argument("--watch", type=float, default=600, metavar="SECONDS", help="how long to wait for the phone to hold it (default 600)")
    arguments = parser.parse_args(argv)
    if not 1 <= arguments.chunk <= CHUNK_LARGEST:
        parser.error("--chunk must be 1 to %d" % CHUNK_LARGEST)
    if not arguments.clear and not arguments.apk:
        parser.error("an APK to send, or --clear")
    if not re.fullmatch(r"[0-9a-f]{1,32}", arguments.phone):
        parser.error("the phone id is its ident: lower-case hex")
    return arguments


def main(argv, connect=None):
    arguments = parse_arguments(argv)
    facts = None
    if not arguments.clear:
        facts, why = apk_facts(arguments.apk, apksigner_path())
        if why:
            print("androidota: " + why, flush=True)
            return 2
    connection = (connect or otaflash.Conn)(otaflash.env("MQTT_HOST"), int(os.environ.get("MQTT_PORT", "1883")),
                                            otaflash.env("MQTT_USERNAME"), otaflash.env("MQTT_PASSWORD"),
                                            "androidota-%d" % (os.getpid() % 100000))
    try:
        phone = Phone(connection, arguments.phone)
        phone.listen(STATE_SECONDS)
        if arguments.clear:
            old = phone.manifest.get("chunks", 0) if isinstance(phone.manifest, dict) else 0
            return 0 if phone.clear(old) else 2
        why = refusal(facts, phone.state)
        if why:
            print("androidota: " + why, flush=True)
            return 2
        print("sending versionCode %d, %d bytes, %d chunks of %d" % (facts["versionCode"], facts["size"], -(-facts["size"] // arguments.chunk),
                                                                     arguments.chunk), flush=True)
        if not send(phone, facts, arguments.chunk, 60.0):
            return 2
        if not confirm(phone, facts["versionCode"], arguments.watch):
            print("androidota: the phone did not hold it within %d s; the chunks stay retained for it (androidota.py %s --clear removes them)"
                  % (arguments.watch, arguments.phone), flush=True)
            return 2
        return 0 if phone.clear(-(-facts["size"] // arguments.chunk)) else 2
    finally:
        connection.close()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
