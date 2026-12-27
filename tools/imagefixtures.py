"""Test images and keys shared by the image tools' tests: the smallest application image the image readers accept, a
signature sector, and a throwaway signing key. Never a real image or key."""
import struct
import subprocess
from pathlib import Path

FLASH_MODE, FLASH_SIZE_FREQ = 0x02, 0x4F
SITE_SLUG = "cvsfl"   # the path the firmware site is published under (lumilang-installer's mksite.py SLUG)


def app_image(version="0.1.0+testpage", project="panel", pad=0x400, number=6611):
    """The smallest application image the image readers accept; `number` is its build number (OTA-2)."""
    b = bytearray(b"\0" * pad)
    b[0] = 0xE9
    b[1] = 1
    b[2] = FLASH_MODE
    b[3] = FLASH_SIZE_FREQ
    struct.pack_into("<II", b, 0x20, 0xABCD5432, number)
    b[0x20 + 16:0x20 + 16 + len(version)] = version.encode()
    b[0x20 + 48:0x20 + 48 + len(project)] = project.encode()
    return bytes(b)


def signed(blob, seed):
    """`blob` padded to a sector, then a signature sector whose key is `seed` bytes."""
    body = blob + b"\xff" * (-len(blob) % 4096)
    sig = bytearray(4096)
    sig[0], sig[1] = 0xE7, 0x02
    sig[36:36 + 776] = bytes([seed]) * 776
    return body + bytes(sig)


def throwaway_key(directory):
    """A fresh RSA-3072 PEM made for this run only, never a real key."""
    path = Path(directory) / "throwaway.pem"
    subprocess.run(["openssl", "genrsa", "-out", str(path), "3072"], check=True, capture_output=True)
    return path.read_text()
