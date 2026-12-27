#!/usr/bin/env python3
"""The publishing job's signer over a small artifacts tree with throwaway keys; the real espsecure judges it. @req CI-58

    . $IDF_PATH/export.sh && python3 tools/test_release_sign.py
    python3 tools/test_release_sign.py --help    this text

No key is stored: all three are made per run.
"""
import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
for folder in ("plugin", "tools"):
    sys.path.insert(0, str(ROOT / folder))

import ota_signature  # noqa: E402
import plugc  # noqa: E402

TOOL = ROOT / "tools" / "release_sign.py"
SECTOR = ota_signature.SIG_SECTOR
ESP32S3, ESP32C3, ESP32P4 = 9, 5, 18
APP_AT = 0x10000


def run(command, **options):
    return subprocess.run(command, capture_output=True, check=True, **options).stdout


def new_key(directory, name):
    path = directory / f"{name}.pem"
    run(["openssl", "genrsa", "-out", str(path), "3072"])
    return path


def public_der(key):
    return run(["openssl", "rsa", "-in", str(key), "-RSAPublicKey_out", "-outform", "DER"])


def app(chip, embedded=b"", label=b"app"):
    """The parts of an app image the signer reads: the magic, the chip, the app descriptor's magic and a verify key."""
    header = bytearray(32)
    header[0], header[12] = 0xE9, chip
    return bytes(header) + plugc.APP_DESC_MAGIC.to_bytes(4, "little") + label + bytes(300) + embedded + bytes(500)


def signed(blob, key, directory):
    source, out = directory / "unsigned", directory / "signed"
    source.write_bytes(blob)
    run([sys.executable, "-m", "espsecure", "sign-data", "--version", "2", "--keyfile", str(key), "--output", str(out), str(source)])
    return out.read_bytes()


def verifies(blob, key, directory):
    path = directory / "verify"
    path.write_bytes(blob)
    return subprocess.run([sys.executable, "-m", "espsecure", "verify-signature", "--version", "2", "--keyfile", str(key), str(path)],
                          capture_output=True).returncode == 0


def merged(application):
    return b"\xe9" + bytes(31) + b"\xff" * (APP_AT - 32) + application


def tree(directory, files):
    for name, blob in files.items():
        (directory / name).parent.mkdir(parents=True, exist_ok=True)
        (directory / name).write_bytes(blob)
    return directory


def read(directory):
    return {str(path.relative_to(directory)): path.read_bytes() for path in sorted(directory.rglob("*.bin"))}


def release_sign(artifacts, key, dev=None):
    environment = {name: value for name, value in os.environ.items() if name not in (plugc.SIGN_ENV, "PANEL_OTA_DEV_KEY")}
    environment |= {name: pem.read_text() for name, pem in ((plugc.SIGN_ENV, key), ("PANEL_OTA_DEV_KEY", dev)) if pem}
    done = subprocess.run([sys.executable, str(TOOL), str(artifacts)], capture_output=True, text=True, env=environment)
    return done.returncode, done.stdout + done.stderr


def channel_checks(channel, after, release, dev, scratch):
    """The dev channel's copies: `channel` as built, `after` the tree once signed."""
    copies = [name for name in channel if name != "panel-esp32s3/panel-esp32s3-dev.bin"]
    for name in copies:
        yield f"{name} verifies with the dev key alone", verifies(after[name], dev, scratch) and not verifies(after[name], release, scratch)
    yield "the merged dev image holds the dev-signed app", \
        after["panel-esp32s3/panel-esp32s3-dev.bin"] == merged(after["panel-esp32s3/panel-ota-esp32s3-dev.bin"])


def checks(scratch):
    release, dev, build = (new_key(scratch, name) for name in ("release", "dev", "build"))
    release_public, dev_public = public_der(release), public_der(dev)
    panel = signed(app(ESP32S3, release_public), build, scratch)
    twin = signed(app(ESP32S3, release_public), build, scratch)
    reused = signed(app(ESP32S3, release_public, b"reused"), dev, scratch)
    loader = signed(app(ESP32C3, label=b"loader"), build, scratch)
    small = signed(app(ESP32C3, release_public, b"small"), build, scratch)
    shipped, small_class = "panel-esp32s3", "panel-esp32c3-4mb/flash-parts/panel-esp32c3-4mb"
    published = {f"{shipped}/panel-ota-esp32s3.bin": panel, f"{shipped}/panel-esp32s3.bin": merged(panel),
                 f"{shipped}/flash-parts/panel-esp32s3/panel.bin": panel, f"{small_class}/panel.bin": small, f"{small_class}/chainload.bin": loader}
    channel = {f"{shipped}/panel-ota-esp32s3-dev.bin": twin, f"{shipped}/panel-esp32s3-dev.bin": merged(twin),
               f"{shipped}/flash-parts/panel-esp32s3-dev/panel.bin": twin}
    untouched = {"panel-esp32s3-exp/panel-ota-esp32s3-exp-dev.bin": reused,
                 "panel-esp32p4/panel-ota-esp32p4.bin": app(ESP32P4), "probe-esp32s3/probe.bin": app(ESP32S3)}
    artifacts = tree(scratch / "artifacts", {**published, **channel, **untouched})
    status, output = release_sign(artifacts, release, dev)
    after = read(artifacts)
    yield f"signing succeeds ({output.strip()[-300:]})", status == 0
    if status:
        return
    for name, blob in published.items():
        if name != f"{shipped}/panel-esp32s3.bin":   # the merged image, checked below
            yield f"{name} verifies with the release key and no longer with the build's", \
                verifies(after[name], release, scratch) and not verifies(after[name], build, scratch)
            yield f"{name} keeps every byte before its signature", after[name][:-SECTOR] == blob[:-SECTOR]
    yield "the merged image holds the release-signed app", after[f"{shipped}/panel-esp32s3.bin"] == merged(after[f"{shipped}/panel-ota-esp32s3.bin"])
    yield from channel_checks(channel, after, release, dev, scratch)
    yield "a dev file of an earlier publish, the unsigned P4 image and the probe are left alone", all(after[name] == blob for name, blob in untouched.items())
    reference = signed(published[f"{shipped}/panel-ota-esp32s3.bin"][:-SECTOR], release, scratch)[-SECTOR:]
    ours = after[f"{shipped}/panel-ota-esp32s3.bin"][-SECTOR:]
    # PSS salts each signature, so the signature (812..1196) and the block's CRC after it are the only bytes that may differ.
    yield "the signature block is espsecure's but for the salted signature and its CRC", \
        ours[:812] == reference[:812] and ours[1200:] == reference[1200:] and ours[812:1196] != reference[812:1196]
    status, output = release_sign(artifacts, release, dev)
    yield "a second run over a reused publish changes nothing", status == 0 and read(artifacts) == after

    unsigned = app(ESP32S3, release_public)
    refusals = (
        ("a signed image and no release key", {f"{shipped}/panel-ota-esp32s3.bin": panel}, None, "no release key"),
        ("an unsigned esp32s3 image", {f"{shipped}/panel-ota-esp32s3.bin": unsigned}, release, "is not signed"),
        ("an app that embeds another key", {f"{shipped}/panel-ota-esp32s3.bin": signed(app(ESP32S3, dev_public), dev, scratch)},
         release, "ota_release.pub"),
        ("a dev file signed by its build and no dev key", {f"{shipped}/panel-ota-esp32s3-dev.bin": twin}, release, "no dev key"),
        ("a merged image whose app has no copy of its own", {f"{shipped}/panel-esp32s3.bin": merged(panel)}, release, "another key"),
        ("one bad image beside a good one", {f"{shipped}/panel-ota-esp32s3.bin": panel, f"{small_class}/panel.bin": app(ESP32C3)}, release,
         "is not signed"),
    )
    for number, (name, files, key, reason) in enumerate(refusals):
        artifacts = tree(scratch / f"refused-{number}", files)
        status, output = release_sign(artifacts, key)
        yield f"refused, nothing written: {name} ({output.strip()[-200:]})", status != 0 and reason in output and read(artifacts) == files
    artifacts = tree(scratch / "fork", {f"{shipped}/panel-ota-esp32s3.bin": unsigned})
    yield "no key and nothing signed, a fork's publish, passes", release_sign(artifacts, None)[0] == 0

    flag = plugc.verify_key_flag(scratch, dev.read_text(), plugc.embedded_signer(dev.read_text(),
                                 {plugc.VERIFY_KEY_ENV: str(public_pem(release, scratch))}))
    yield "a build signed with the dev key embeds the stated release public key", \
        Path(flag.split("=", 1)[1].strip()).read_bytes() == release_public
    yield "without a signing key nothing is embedded", plugc.embedded_signer(None, {plugc.VERIFY_KEY_ENV: "absent"}) is None
    committed = plugc.embedded_signer(dev.read_text(), {plugc.VERIFY_KEY_ENV: "panel/ota_release.pub"})
    yield "the tree's release public key reads as an RSA-3072 key", committed is not None and len(committed) == len(release_public)
    print(f"  panel/ota_release.pub sha256 {hashlib.sha256(committed).hexdigest()[:16]}")


def public_pem(key, directory):
    path = directory / "release.pub"
    path.write_bytes(run(["openssl", "rsa", "-in", str(key), "-RSAPublicKey_out"]))
    return path


def main():
    if "--help" in sys.argv[1:]:
        print(__doc__)
        return 0
    failed = total = 0
    with tempfile.TemporaryDirectory(prefix="release-sign-") as directory:
        for name, passed in checks(Path(directory)):
            total += 1
            failed += not passed
            print(f"{'ok  ' if passed else 'FAIL'} {name.splitlines()[0] if passed else name}")
    print(f"release sign: {total - failed}/{total} checks pass")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
