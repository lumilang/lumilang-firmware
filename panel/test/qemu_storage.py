#!/usr/bin/env python3
"""Plugin storage end to end on the emulated chip: a planned compaction at start-up and a local upload that packs first.

Tinylab or full lab (espsim boots the esp32c3 image); a lab check, not a CI step:

    python3 panel/test/qemu_storage.py [--no-build]

After each, every app in the flash image is compared with its digest.

@req PLG-43 @req PLG-186
"""
import argparse
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zlib
from pathlib import Path

PORT = 18080
os.environ["SIM_NET"] = f"user,hostfwd=tcp:127.0.0.1:{PORT}-:80"   # read by espsim when it is imported
sys.path.insert(0, str(Path(__file__).resolve().parent))
import qemu_depth  # noqa: E402  - the emulator's console helpers: alive, check
from qemu_depth import check, espsim  # noqa: E402

BLOCK = 4096
TABLE = (espsim.PANEL / "partitions.qemu.csv").read_text()
OFFSET, SIZE = (int(number, 16) for number in
                re.search(r"^storage,\s*data,\s*spiffs,\s*(0x\w+),\s*(0x\w+)", TABLE, re.M).groups())
OCCUPIED, PENDING = 1, 4   # pluginfs.h PLUGINFS_FLAG_*
BOOTED = r"plugin storage mounted: \d+ blocks \((\d+) free\)"


def app(name, blocks):
    """A stored document of exactly `blocks` blocks less 100 bytes, every block different."""
    head = f'{{"lumilang":1,"id":"{name}","root":{{"type":"label","text":"'
    size = blocks * BLOCK - 100 - len(head) - 4
    text = "".join(f"{name}{index:06d}" for index in range(size // (len(name) + 6) + 1))[:size]
    return (head + text + '"}}').ljust(blocks * BLOCK - 100).encode()


def row(name, data, start, planned=None):
    return struct.pack("<16s24sI32s16sBBHHH", name.encode(), f"{name}.json".encode(), len(data),
                       hashlib.sha256(data).digest(), b"1", OCCUPIED | (PENDING if planned else 0), 0, start,
                       -(-len(data) // BLOCK), planned or 0)


def store(rows, blocks):
    """A `storage` partition: one valid table page and the bytes at their blocks."""
    image = bytearray(b"\xff" * SIZE)
    table = b"".join(rows)
    image[:16 + len(table)] = struct.pack("<IIII", 0x53464C50, 7, len(rows), zlib.crc32(table)) + table
    for start, data in blocks:
        image[start * BLOCK:start * BLOCK + len(data)] = data
    return image


def write_flash(image):
    flash = bytearray(espsim.FLASH_IMG.read_bytes())
    flash[OFFSET:OFFSET + SIZE] = image
    espsim.FLASH_IMG.write_bytes(flash)


def stored():
    """Each settled app of the stopped emulator's storage and whether its bytes match its digest."""
    image = espsim.FLASH_IMG.read_bytes()[OFFSET:OFFSET + SIZE]
    pages = [struct.unpack_from("<IIII", image, page * BLOCK) for page in range(2)]
    valid = [page for page in range(2) if pages[page][0] == 0x53464C50 and pages[page][2] <= 8
             and zlib.crc32(image[page * BLOCK + 16:page * BLOCK + 16 + 100 * pages[page][2]]) == pages[page][3]]
    page = max(valid, key=lambda number: pages[number][1])
    found = {}
    for index in range(pages[page][2]):
        name, _, length, digest, _, flags, dirty, start, _, _ = struct.unpack_from("<16s24sI32s16sBBHHH", image, page * BLOCK + 16 + 100 * index)
        data = image[start * BLOCK:start * BLOCK + length]
        found[name.rstrip(b"\0").decode()] = flags & (OCCUPIED | PENDING) == OCCUPIED and not dirty and hashlib.sha256(data).digest() == digest
    return found


def start():
    """Boots; the first 'storage mounted' line, or None when the panel restarted or never got there."""
    subprocess.run(["python3", espsim.__file__, "start"], check=True, stdout=subprocess.DEVNULL, env=os.environ)
    said = espsim.wait_for(BOOTED, 0, 90.0)
    if said:
        subprocess.run(["python3", espsim.__file__, "wait-boot", "--timeout", "60"], stdout=subprocess.DEVNULL)
    return said


def stop():
    subprocess.run(["python3", espsim.__file__, "stop"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def boots():
    return len(re.findall(r"@@BOOT|cpu_start: Multicore|cpu_start: Unicore", espsim.log_since(0)))


def stopped_moves():
    """Three apps behind a gap of two blocks, all planned to move, the first one copied up to its third block."""
    names = (("first", 9), ("second", 6), ("third", 2))
    rows, blocks, start_at = [], [], 4
    for name, count in names:
        data = app(name, count)
        rows.append(row(name, data, start_at, start_at - 2))
        blocks.append((start_at, data))
        start_at += count
    blocks.append((2, app("first", 9)[:3 * BLOCK]))   # lands on the first block of its own old place
    return store(rows, blocks)


def no_long_run():
    """Apps with three free blocks between them: room for 12 more blocks, but nowhere 12 in a row."""
    rows, blocks, start_at = [], [], 3
    for index in range(6):
        name = f"app{index}"
        data = app(name, 4)
        rows.append(row(name, data, start_at))
        blocks.append((start_at, data))
        start_at += 7
    return store(rows, blocks)


def request(path, data=None, **headers):
    asked = urllib.request.Request(f"http://127.0.0.1:{PORT}{path}", data=data, headers={name.replace("_", "-"): value for name, value in headers.items()})
    try:
        with urllib.request.urlopen(asked, timeout=90) as answer:
            return answer.status, answer.read().decode()
    except urllib.error.HTTPError as refused:
        return refused.code, refused.read().decode()
    except OSError as broken:
        return 0, str(broken)


def turn_on_page():
    """Local editing opened from the home screen and turned on; the code on the glass."""
    pressed = set()
    for _ in range(20):
        widgets = espsim.fetch_tree()
        found = re.search(r"\b(\d{3}) (\d{3})\b", " ".join(widget["text"] or "" for widget in widgets))
        if found:
            return found[1] + found[2]
        for name in ("open_local-edit", "local_toggle"):
            if name not in pressed and any(widget["name"] == name for widget in widgets):
                pressed.add(name)
                subprocess.run(["python3", espsim.__file__, "click", name], stdout=subprocess.DEVNULL)
                break
        time.sleep(2)
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--no-build", action="store_true", help="boot the last build")
    if not parser.parse_args().no_build:
        subprocess.run(["python3", espsim.__file__, "build", "launcher", "local-edit"], check=True, env={**os.environ, "PLUG_LINK": "openeth"})
    stop()

    write_flash(stopped_moves())
    said = start()
    check(said is not None, "a store with planned moves is mounted")
    time.sleep(3)
    check(boots() <= 1, f"...in one start ({boots()} seen)")
    stop()
    check(stored() == {"first": True, "second": True, "third": True}, f"...and every app is whole ({stored()})")

    espsim.blank_nvs()   # local editing off, whatever an earlier run kept
    write_flash(no_long_run())
    check(start() is not None, "a store without a long free run is mounted")
    code = turn_on_page()
    check(code is not None, "local editing shows its code")
    if code:
        status, body = request("/api/connect", b"", X_Pairing=code)
        check(status == 200, f"the code opens a connection ({status})")
        token = "Bearer " + json.loads(body).get("token", "") if status == 200 else ""
        status, body = request("/api/try", app("added", 12), Authorization=token)   # a trial is stored like any other, under a name of its own
        check(status == 200, f"a 12-block upload is stored ({status} {body[:120]})")
        check(qemu_depth.alive() and boots() <= 1, "...and the panel answers")
    stop()
    check(stored() == {**{f"app{index}": True for index in range(6)}, ".trial": True}, f"...and every app is whole ({stored()})")
    print(f"qemu_storage: {len(qemu_depth.fails)} failed")
    return 1 if qemu_depth.fails else 0


if __name__ == "__main__":
    sys.exit(main())
