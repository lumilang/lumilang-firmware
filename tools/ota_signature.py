#!/usr/bin/env python3
"""The OTA signature block's layout and the dev manifest's signer, read off the site with no private key. @req OTA-2 @req DEV-58

Imported by plugc, mksite and otaflash; it reads no repository file, so a job that runs plugc reads nothing more."""
import hashlib
import json
import os
import re
import subprocess
import urllib.parse
import urllib.request

SIG_SECTOR = 4096
KEY_AT, KEY_LEN = 36, 776           # the RSA-3072 key inside a secure-boot-v2 signature block
SIGNATURE_LINE = "sig "       # the last line: hex RSA PKCS#1 v1.5 / SHA-256 over every byte before it (OTA-2)


def block_key(block):
    """The digest (16 hex) of the key in one signature block."""
    return hashlib.sha256(block[KEY_AT:KEY_AT + KEY_LEN]).hexdigest()[:16]


# The firmware site: the build setting PANEL_FIRMWARE_ORIGIN (store_url.h PANEL_FW_ORIGIN), "" when it is unset.
FIRMWARE_ORIGIN = os.environ.get("PANEL_FIRMWARE_ORIGIN", "")
DEV_MANIFEST = "firmware/firmware.json"                                        # store_url.h PANEL_DEV_MANIFEST, under it
MODULUS_BYTES = 384   # namecheck: ok the RSA modulus is a whole word
SHA256_DIGEST_INFO = bytes.fromhex("3031300d060960864801650304020105000420")


def pem_modulus(pem):   # namecheck: ok the RSA modulus is a whole word
    """The RSA modulus of a private key PEM; ValueError when openssl cannot read it."""
    made = subprocess.run(["openssl", "rsa", "-noout", "-modulus"], input=(pem + "\n").encode(), capture_output=True)
    found = re.search(rb"Modulus=([0-9A-F]+)", made.stdout)
    if made.returncode or not found:
        raise ValueError(f"openssl could not read the signing key (exit {made.returncode})")
    return int(found.group(1), 16)


def pem_key_digest(pem):
    """image_key() of an image this private key (RSA-3072, e 65537) signs, as espsecure lays the block out. @req DEV-58"""
    return hashlib.sha256(key_block(pem_modulus(pem), 65537)).hexdigest()[:16]


def key_block(modulus, exponent):   # namecheck: ok the RSA modulus is a whole word
    """The KEY_LEN bytes at KEY_AT of a secure-boot-v2 signature block: n, e, R^2 mod n and -1/n mod 2^32, little-endian."""
    return (modulus.to_bytes(MODULUS_BYTES, "little") + exponent.to_bytes(4, "little")
            + pow(2, 2 * 8 * MODULUS_BYTES, modulus).to_bytes(MODULUS_BYTES, "little")
            + (-pow(modulus, -1, 2 ** 32) % 2 ** 32).to_bytes(4, "little"))


def der_integer(value):
    raw = value.to_bytes(value.bit_length() // 8 + 1, "big")
    return b"\x02" + der_length(len(raw)) + raw


def der_length(length):
    if length < 0x80:
        return bytes([length])
    raw = length.to_bytes((length.bit_length() + 7) // 8, "big")
    return bytes([0x80 | len(raw)]) + raw


def fetch(url, tail=None):
    """The bytes at `url`, or only its last `tail` bytes (a range request; a server that ignores it sends them all)."""
    request = urllib.request.Request(url, headers={"Range": f"bytes=-{tail}"} if tail else {})
    with urllib.request.urlopen(request, timeout=10) as reply:
        return reply.read()[-tail:] if tail else reply.read()


def manifest_signer(url):
    """(RSAPublicKey DER, digests of the manifest's dev rows) of the key that signs the manifest at `url`: read from its
    release image's signature block, kept only when it verifies the manifest's signature line. ValueError otherwise,
    OSError when unreachable. Nothing private is read. @req DEV-58"""
    text = fetch(url).decode()
    body, _, signature = text.partition("\n" + SIGNATURE_LINE)
    manifest = json.loads(body)
    rows = [row for entry in (manifest, *manifest.get("chips", {}).values()) for row in entry.get("images", [])]
    release = next((row for row in rows if row.get("key") == "release"), None)
    if not release or not signature.strip():
        raise ValueError(f"{url} names no release image or carries no signature")
    block = fetch(urllib.parse.urljoin(url, release["url"]), SIG_SECTOR)
    if len(block) != SIG_SECTOR or block[0] != 0xE7 or block_key(block) != release["digest"]:
        raise ValueError(f"{release['url']}'s signature block is not the release key {release['digest']}")
    modulus = int.from_bytes(block[KEY_AT:KEY_AT + MODULUS_BYTES], "little")   # namecheck: ok the RSA modulus is a whole word
    exponent = int.from_bytes(block[KEY_AT + MODULUS_BYTES:KEY_AT + MODULUS_BYTES + 4], "little")
    padded = b"\0\1" + b"\xff" * (MODULUS_BYTES - 3 - len(SHA256_DIGEST_INFO) - 32) + b"\0"
    expected = padded + SHA256_DIGEST_INFO + hashlib.sha256((body + "\n").encode()).digest()
    if pow(int.from_bytes(bytes.fromhex(signature.strip()), "big"), exponent, modulus).to_bytes(MODULUS_BYTES, "big") != expected:
        raise ValueError(f"the release key {release['digest']} does not verify {url}")
    sequence = der_integer(modulus) + der_integer(exponent)
    return b"\x30" + der_length(len(sequence)) + sequence, {row["digest"] for row in rows if row.get("key") == "dev"}
