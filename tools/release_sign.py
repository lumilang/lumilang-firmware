#!/usr/bin/env python3
"""Replace the build's signature on every published panel image with the release key's. @req CI-58 @req OTA-2

    PANEL_OTA_KEY=<release PEM> PANEL_OTA_DEV_KEY=<dev PEM> python3 tools/release_sign.py ARTIFACTS

ARTIFACTS holds the run's downloaded artifacts. The build signs with a key of its own run and embeds panel/ota_release.pub; a
file or directory named *-dev gets the dev channel's signature, every other one the release key's. Nothing is written unless
every image passes. Without a key it signs nothing of that kind and refuses any signed image of it. Needs openssl only: espsecure ships no wheel, and
installing it would put a source build and its dependencies beside the release key (tools/test_release_sign.py holds
the signature block to espsecure's).
"""
import argparse
import hashlib
import os
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

import ota_signature

KEY_VARIABLE = "PANEL_OTA_KEY"
DEV_KEY_VARIABLE = "PANEL_OTA_DEV_KEY"
SECTOR = ota_signature.SIG_SECTOR
BLOCK_MAGIC = b"\xe7\x02\x00\x00"       # secure boot v2, RSA
BLOCK_CHECKED = 1196                    # the bytes a signature block's CRC-32, stored after them, covers
APP_DESCRIPTOR = (0xABCD5432).to_bytes(4, "little")     # at 0x20 of an app image, in no bootloader or merged image
SIGNED_CHIPS = {9: "esp32s3", 5: "esp32c3"}             # image header chip id; plugc.SIGN_CHIPS
LOADER = "chainload.bin"                # signed, but embeds no verify key
EXPONENT = 65537


class Refused(Exception):
    pass


def signature_offsets(blob):
    """Where a signature block starts in an app image or in a merged image holding one."""
    return [offset for offset in range(0, len(blob) - SECTOR + 1, SECTOR)
            if blob[offset:offset + 4] == BLOCK_MAGIC
            and zlib.crc32(blob[offset:offset + BLOCK_CHECKED]) == int.from_bytes(blob[offset + BLOCK_CHECKED:][:4], "little")]


def signer_at(blob, offset):
    return ota_signature.block_key(blob[offset:offset + SECTOR])


def openssl(arguments, pem):
    """`openssl <arguments>` with the private key on stdin, so it is never written to disk."""
    made = subprocess.run(["openssl", *arguments], input=(pem + "\n").encode(), capture_output=True)
    if made.returncode:
        raise Refused(f"openssl {arguments[0]} could not use {KEY_VARIABLE} or {DEV_KEY_VARIABLE} (exit {made.returncode})")
    return made.stdout


def signature_sector(content, pem):
    """The secure boot v2 sector for `content`, an image already padded to a sector: RSA-3072 PSS over its SHA-256."""
    digest = hashlib.sha256(content).digest()
    with tempfile.NamedTemporaryFile() as handle:
        handle.write(digest)
        handle.flush()
        signature = openssl(["pkeyutl", "-sign", "-inkey", "/dev/stdin", "-in", handle.name, "-pkeyopt", "digest:sha256",
                             "-pkeyopt", "rsa_padding_mode:pss", "-pkeyopt", "rsa_pss_saltlen:32"], pem)
    block = BLOCK_MAGIC + digest + ota_signature.key_block(ota_signature.pem_modulus(pem), EXPONENT) + signature[::-1]
    return (block + zlib.crc32(block).to_bytes(4, "little") + bytes(16)).ljust(SECTOR, b"\xff")


def release_key(pem):
    """(public DER, key digest) of the release key; Refused unless a signature block can hold it."""
    public = openssl(["rsa", "-RSAPublicKey_out", "-outform", "DER"], pem)
    if len(public) != 398 or not public.endswith(EXPONENT.to_bytes(3, "big")):
        raise Refused(f"{KEY_VARIABLE} or {DEV_KEY_VARIABLE} is not an RSA-3072 key with exponent {EXPONENT}")
    return public, ota_signature.pem_key_digest(pem)


def needs_signature(name, blob, public, digest):
    """True for an app image that carries its build's signature; Refused when it may not publish. `public` is the release key's
    public half, which every image embeds, and `digest` the signer this one must have; None without that key."""
    if blob[:1] != b"\xe9" or blob[0x20:0x24] != APP_DESCRIPTOR:
        return False
    if len(blob) - SECTOR not in signature_offsets(blob):
        if digest and any(part.startswith("panel") for part in name.parts) and blob[12] in SIGNED_CHIPS:
            raise Refused(f"{name} is not signed: its build had no key, so a board would check no update")
        return False
    if not digest:
        raise Refused(f"{name} is signed by its build and there is no release key or, for a -dev file, no dev key ({KEY_VARIABLE} or "
                      f"{DEV_KEY_VARIABLE} empty: the release environment's secret OTA_SIGNING_KEY or OTA_DEV_SIGNING_KEY is not set): "
                      "it would publish with a signature no panel accepts")
    if signer_at(blob, len(blob) - SECTOR) == digest:
        return False    # reused from the last publish
    if name.name != LOADER and public not in blob:
        raise Refused(f"{name} does not embed the release key's public half, so it would refuse the manifest: "
                      "panel/ota_release.pub and the release key differ")
    return True


def resigned(artifacts, files, pem, public, digest):
    """{path: new bytes} for each of `files` whose signature changes to `pem`'s."""
    replaced = {blob[-SECTOR:]: signature_sector(blob[:-SECTOR], pem) for path, blob in files.items()
                if needs_signature(path.relative_to(artifacts), blob, public, digest)}
    written = {}
    for path, blob in files.items():
        result = blob
        for old, new in replaced.items():
            result = result.replace(old, new)
        if any(signer_at(result, offset) != digest for offset in signature_offsets(result)):
            raise Refused(f"{path.relative_to(artifacts)} still holds another key's signature, or one with no release key")
        if result != blob:
            written[path] = result
    return written


def release(artifacts, pem, dev_pem):
    """{path: new bytes} for every published file under `artifacts` whose signature changes; Refused otherwise."""
    shipped, development = {}, {}
    for path in sorted(artifacts.rglob("*.bin")):
        is_dev = any(Path(part).stem.endswith("-dev") for part in path.relative_to(artifacts).parts)
        (development if is_dev else shipped)[path] = path.read_bytes()
    public, digest = release_key(pem) if pem else (None, None)
    dev_digest = release_key(dev_pem)[1] if dev_pem else None
    if dev_pem and not pem:
        raise Refused(f"{DEV_KEY_VARIABLE} without {KEY_VARIABLE}: what the dev channel's images embed cannot be checked")
    return {**resigned(artifacts, shipped, pem, public, digest), **resigned(artifacts, development, dev_pem, public, dev_digest)}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("artifacts", type=Path)
    artifacts = parser.parse_args().artifacts
    if not artifacts.is_dir():
        parser.error(f"{artifacts} is not a directory")
    try:
        written = release(artifacts, *((os.environ.get(name) or "").strip() for name in (KEY_VARIABLE, DEV_KEY_VARIABLE)))
    except (Refused, ValueError) as why:
        print(f"::error::release_sign refused: {why}")
        return 1
    for path, blob in written.items():
        path.write_bytes(blob)
        print(f"release_sign: {path.relative_to(artifacts)} carries its publishing key's signature")
    print(f"release_sign: {len(written)} files changed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
