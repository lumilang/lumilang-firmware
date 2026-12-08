#!/usr/bin/env python3
# @req APP-22
"""
tools/androidota.py asked without a phone, a broker or the Android SDK.

    python3 tools/test_androidota.py

A sender that sends the wrong APK is invisible from this end: the phone refuses it minutes later, or worse, keeps
it. So what is held here is the refusal before any byte (no phone state, another signer, not newer, unsigned, a manifest
that does not describe the file, too large, no apksigner), the chunks being otaflash's own bytes, the manifest going up
only after every chunk, and the retained messages going once the phone holds the APK or on --clear. The broker is a
stand-in that plays the phone's up/apk/state; apksigner is a script that runs `java`, found only in ANDROID_HOME_DIR/jdk as
in a lab, and that "java" reads the signer off the file's name.
"""
import contextlib
import hashlib
import io
import json
import os
import random
import stat
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import androidota  # noqa: E402
import otaflash  # noqa: E402

failures = []
PHONE = "ab12" * 8
SIGNER = "c1" * 32
PASSWORD = "not-a-real-password-7f3a"


def check(what, ok, detail=""):
    print(("  ok   " if ok else "  FAIL ") + what)
    if not ok:
        failures.append("%s%s" % (what, (" [%s]" % detail) if detail else ""))


class Broker:
    """A broker with a phone behind it: it holds what is retained and answers up/apk/state as the test says."""
    made = []
    state = None                   # what the phone's retained up/apk/state says now
    holds_after_manifest = True    # whether the phone ends up holding what the manifest offers
    retained = {}

    def __init__(self, host, port, user, password, client_id):
        self.published, self.closed, self.inbox, self.after_subscribe = [], False, [], []
        Broker.made.append(self)

    def subscribe(self, *topics):
        if Broker.state is not None:
            self.after_subscribe.append(("disp/%s/up/apk/state" % PHONE, json.dumps(Broker.state).encode(), 1))
        old = Broker.retained.get("disp/%s/dn/apk/manifest" % PHONE)
        if old:
            self.after_subscribe.append(("disp/%s/dn/apk/manifest" % PHONE, old, 1))

    def pump(self, timeout=0.0, flags=False):
        """As a real broker: the first pump after a subscribe sees only the SUBACK, the retained messages come next."""
        got, self.inbox, self.after_subscribe = self.inbox, self.after_subscribe, []
        return got

    def publish(self, topic, payload=b"", qos=1, wait=60.0, sink=None, retain=False):
        self.published.append((topic, bytes(payload), retain))
        Broker.retained[topic] = bytes(payload)
        if topic.endswith("/dn/apk/manifest") and payload and Broker.holds_after_manifest:
            held = dict(Broker.state or {}, held=json.loads(payload)["versionCode"], have=0, of=0)
            self.inbox.append(("disp/%s/up/apk/state" % PHONE, json.dumps(held).encode(), 1))
        return True

    def close(self):
        self.closed = True


def sdk(directory):
    """An ANDROID_HOME_DIR whose apksigner, like the real one, runs `java`; only its jdk/bin/java prints a signer: none
    for a name with "unsigned", another for one with "other"."""
    tool = directory / "sdk" / "build-tools" / "34.0.0" / "apksigner"
    runtime = directory / "jdk" / "bin" / "java"
    for path, text in ((tool, "#!/bin/sh\nexec java \"$@\"\n"),
                       (runtime, "#!/bin/sh\ncase \"$3\" in\n  *unsigned*) echo 'DOES NOT VERIFY' >&2; exit 1;;\n"
                              "  *other*) echo 'Signer #1 certificate SHA-256 digest: %s';;\n"
                              "  *) echo 'Signer #1 certificate SHA-256 digest: %s';;\nesac\n" % ("c2" * 32, SIGNER))):
        path.parent.mkdir(parents=True)
        path.write_text(text)
        path.chmod(path.stat().st_mode | stat.S_IEXEC)
    return directory


def apk(directory, code, size=70000, name="panel-dev", update="https://example.invalid/store/android/dev\n"):
    """A zip with `update` as assets/update.txt (none when None) and `size` bytes of incompressible filler."""
    with zipfile.ZipFile(directory / (name + ".apk"), "w") as archive:
        if update is not None:
            archive.writestr("assets/update.txt", update)
        archive.writestr("filler", random.Random(code).randbytes(size))
    blob = (directory / (name + ".apk")).read_bytes()
    (directory / (name + ".json")).write_text(json.dumps({
        "versionCode": code, "versionName": "0.1.0", "size": len(blob), "sha256": hashlib.sha256(blob).hexdigest(), "file": name + ".apk"}))
    return directory / (name + ".apk"), blob


def run(arguments, home):
    Broker.made = []
    os.environ.update(ANDROID_HOME_DIR=str(home), MQTT_HOST="broker.invalid", MQTT_USERNAME="server", MQTT_PASSWORD=PASSWORD)
    os.environ.pop("JAVA_HOME", None)
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
        try:
            status = androidota.main(arguments, connect=Broker)
        except SystemExit as stop:
            status = stop.code
    return status, out.getvalue()


def nothing_published():
    return not any(connection.published for connection in Broker.made)


def sending(world):
    base, home, good_path, blob, prefix = world
    status, out = run([PHONE, str(good_path), "--watch", "5"], home)
    published = Broker.made[0].published if Broker.made else []
    chunks = [(topic, payload) for topic, payload, retained in published if payload and topic.startswith(prefix) and not topic.endswith("manifest")]
    check("a signed, newer APK is sent and the phone's holding it ends the run", status == 0, out)
    check("the chunks are otaflash's own bytes, one retained topic each, 32,768 bytes of data",
          [body for _, body in chunks] == [payload for _, payload in otaflash.chunks(blob, 32768)]
          and [topic for topic, _ in chunks] == [prefix + str(number) for number in range(len(chunks))] and len(chunks) == 3
          and all(retained for _, payload, retained in published if payload), out)
    sent_manifest(published, prefix, blob, out)


def sent_manifest(published, prefix, blob, out):
    order = [topic.rsplit("/", 1)[1] for topic, payload, _ in published if payload]
    check("the manifest goes up after every chunk, and the manifest is cleared before any", order == ["0", "1", "2", "manifest"]
          and published[0][:2] == (prefix + "manifest", b""), str(order))
    manifest = json.loads([payload for topic, payload, _ in published if topic.endswith("manifest") and payload][0])
    check("the manifest names version, size, hash, chunking and the signer", manifest == {
        "versionCode": 200, "versionName": "0.1.0", "size": len(blob), "sha256": hashlib.sha256(blob).hexdigest(),
        "chunk": 32768, "chunks": 3, "signer": SIGNER}, str(manifest))
    cleared = [topic for topic, payload, _ in published[-4:] if not payload]
    check("once the phone holds it the manifest and the chunks are cleared", cleared == [prefix + "manifest"] + [prefix + str(number) for number in range(3)],
          str(published[-4:]))
    check("the credential is printed nowhere", PASSWORD not in out and "server" not in out, out)
    check("the connection is closed", Broker.made[0].closed)


def state_refusals(world):
    base, home, good_path, blob, prefix = world
    for name, state, path, why in (
            ("a phone that said nothing", None, good_path, "up/apk/state"),
            ("a phone with another signer", dict(Broker.state, signer="d4" * 32), good_path, "signer"),
            ("a phone without a signer", {"installed": 1}, good_path, "signer"),
            ("an APK as old as the installed one", dict(Broker.state, installed=200), good_path, "not above"),
            ("an APK older than the installed one", dict(Broker.state, installed=300), good_path, "not above"),
            ("an APK the phone already holds", dict(Broker.state, held=200), good_path, "not above")):
        Broker.state, Broker.retained = state, {}
        status, out = run([PHONE, str(path)], home)
        check("refused before any byte: %s" % name, status == 2 and nothing_published() and why in out, out)


def refused(what, arguments, home, needle):
    status, out = run(arguments, home)
    check("refused: " + what, status == 2 and nothing_published() and needle in out, out)


def file_refusals(world):
    base, home, good_path, blob, prefix = world
    Broker.state = {"installed": 100, "held": 0, "signer": SIGNER}
    other, _ = apk(base, 200, name="other")
    refused("an APK signed by another key than the phone's", [PHONE, str(other)], home, "signer")
    unsigned, _ = apk(base, 200, name="unsigned")
    refused("an unsigned APK, with what apksigner said", [PHONE, str(unsigned)], home, "DOES NOT VERIFY")
    for what, update in (("no assets/update.txt (built without APK_UPDATE_URL)", None), ("an http:// update folder", "http://example.invalid/\n")):
        no_updates, _ = apk(base, 200, name="no-updates", update=update)
        refused("an APK whose app would look for no update: " + what, [PHONE, str(no_updates)], home, "APK_UPDATE_URL")
    liar, _ = apk(base, 200, name="liar")
    liar.with_suffix(".json").write_text(liar.with_suffix(".json").read_text().replace('"size": ', '"size": 1'))
    refused("a manifest that does not describe the file", [PHONE, str(liar)], home, "does not describe")
    bare, _ = apk(base, 200, name="bare")
    bare.with_suffix(".json").unlink()
    refused("no manifest beside the APK", [PHONE, str(bare)], home, "mkapk.py")
    big = androidota.LARGEST_BYTES
    androidota.LARGEST_BYTES = 1000
    refused("an APK over the phone's limit", [PHONE, str(good_path)], home, "over the")
    androidota.LARGEST_BYTES = big
    saved = os.environ["PATH"]
    os.environ["PATH"] = str(base / "empty")
    refused("no apksigner", [PHONE, str(good_path)], base / "no-sdk", "apksigner is missing")
    os.environ["PATH"] = saved
    refused("a chunk the phone cannot take", [PHONE, str(good_path), "--chunk", "32769"], home, "--chunk")
    refused("an id that is not an ident", ["not an ident", str(good_path)], home, "")


def never_held_and_clear(world):
    base, home, good_path, blob, prefix = world
    Broker.state, Broker.holds_after_manifest, Broker.retained = {"installed": 100, "held": 0, "signer": SIGNER}, False, {}
    status, out = run([PHONE, str(good_path), "--watch", "1"], home)
    published = Broker.made[0].published
    check("a phone that never holds it ends the run unconfirmed, and nothing is cleared after the manifest",
          status == 2 and published[-1][0].endswith("manifest") and published[-1][1] != b"" and "--clear" in out, out)
    Broker.holds_after_manifest = True

    status, out = run([PHONE, "--clear"], home)
    published = Broker.made[0].published
    check("--clear removes the retained manifest and its chunks and sends nothing else",
          status == 0 and [topic for topic, payload, _ in published] == [prefix + "manifest"] + [prefix + str(number) for number in range(3)]
          and not any(payload for _, payload, _ in published), str(published))
    status, out = run([PHONE], home)
    check("an APK or --clear is needed", status == 2 and not Broker.made, out)


def main():
    androidota.STATE_SECONDS = 0.05
    with tempfile.TemporaryDirectory() as scratch:
        base = Path(scratch)
        home = sdk(base / "home")
        good_path, blob = apk(base, 200)
        prefix = "disp/%s/dn/apk/" % PHONE
        Broker.state = {"installed": 100, "held": 0, "signer": SIGNER, "have": 0, "of": 0}
        Broker.retained = {}
        world = (base, home, good_path, blob, prefix)
        for section in (sending, state_refusals, file_refusals, never_held_and_clear):
            section(world)
    if failures:
        print("%d failed:" % len(failures))
        for each in failures:
            print(" -", each)
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
