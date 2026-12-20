#!/usr/bin/env python3
"""firstflash - the first USB flash: the probe and the panel in one write, laid out by the board's flash size.

    python3 tools/firstflash.py sizes <panel-parts-dir>
    python3 tools/firstflash.py image <panel-parts-dir> <probe.bin> --flash MB -o flash.bin

A panel build's parts (its flasher_args.json) are written as built except three: ota_1 gets the probe (on the
chain table that is the loader's slot, OTA-11), otadata selects ota_1 so the probe runs first, and below the
build's own header size the bootloader's header says the board's flash. The probe's `boot panel` starts the panel;
a panel that never confirms itself is rolled back to the probe.
sizes: the flash sizes in MB a build serves (its table fits, its header does not exceed them).
image: the whole flash as one file, as the page writes it, for QEMU. <probe.bin> is an app or a merged image.
Exit 0 done, 1 refused, 2 usage.

@req WEB-39
"""
import argparse
import binascii
import hashlib
import json
import struct
import sys
from pathlib import Path

MB = 1 << 20
IMAGE_MAGIC, APP_DESC_MAGIC, APP_DESC_OFFSET = 0xE9, 0xABCD5432, 0x20
TABLE_OFFSET = 0x8000
APP, DATA = 0x00, 0x01
OTA_0, OTA_1, OTADATA = 0x10, 0x11, 0x00
OTA_VALID = 2
HEADER_SIZES = (1, 2, 4, 8, 16, 32, 64, 128)    # the image header's flash-size code is the index


class Refused(Exception):
    pass


def partitions(blob):
    """(label, type, subtype, offset, size) for a partition table image, up to its md5 marker or unwritten flash."""
    out = []
    for start in range(0, len(blob) - 31, 32):
        entry = blob[start:start + 32]
        if struct.unpack_from("<H", entry, 0)[0] != 0x50AA:
            break
        offset, size = struct.unpack_from("<II", entry, 4)
        out.append((entry[12:28].split(b"\0")[0].decode("ascii", "replace"), entry[2], entry[3], offset, size))
    return out


def image_length(blob, start=0):
    """Bytes of the image at `start`: header, segments, checksum padded to 16, and the appended sha256 if any."""
    if blob[start] != IMAGE_MAGIC:
        raise Refused(f"no image at {start:#x}")
    end = start + 24
    for _ in range(blob[start + 1]):
        end += 8 + struct.unpack_from("<I", blob, end + 4)[0]
    length = (end - start + 1 + 15) // 16 * 16 + (32 if blob[start + 23] else 0)
    if start + length > len(blob):
        raise Refused(f"the image at {start:#x} runs past the end of the file")
    return length


def probe_app(blob):
    """The probe's app image, out of an app or out of a merged image's first app partition."""
    if blob[0] == IMAGE_MAGIC and struct.unpack_from("<I", blob, APP_DESC_OFFSET)[0] == APP_DESC_MAGIC:
        return blob[:image_length(blob)]
    apps = [offset for _, kind, _, offset, _ in partitions(blob[TABLE_OFFSET:TABLE_OFFSET + 0xC00]) if kind == APP]
    if not apps:
        raise Refused("the probe file is neither an app image nor a merged image with an app partition")
    return blob[apps[0]:apps[0] + image_length(blob, apps[0])]


def app_build(blob):
    """The first 8 bytes of an app image's ELF hash in hex, as the probe's hello names the panel beside it (WEB-105); None
    when the image carries no app description (esp_app_desc_t follows the image and first segment headers)."""
    if len(blob) < 32 + 208 or struct.unpack_from("<I", blob, 32)[0] != 0xABCD5432:
        return None
    return blob[176:184].hex()


def otadata(slot):
    """otadata's two sectors, the first holding one VALID entry for ota_<slot>: the bootloader boots (seq - 1) % slots."""
    sequence = slot + 1
    entry = struct.pack("<I20sII", sequence, b"\xff" * 20, OTA_VALID,
                        binascii.crc32(struct.pack("<I", sequence), 0xFFFFFFFF) & 0xFFFFFFFF)
    return entry + b"\xff" * (0x2000 - len(entry))


def header_mb(bootloader):
    return HEADER_SIZES[bootloader[3] >> 4]


def with_header(bootloader, flash_mb):
    """The bootloader with its header's flash size set to `flash_mb`, and its appended digest made to match."""
    out = bytearray(bootloader)
    out[3] = HEADER_SIZES.index(flash_mb) << 4 | out[3] & 0x0F
    if out[23]:
        length = image_length(out)
        out[length - 32:length] = hashlib.sha256(out[:length - 32]).digest()
    return bytes(out)


def build(panel_directory):
    """(flasher_args.json, partitions, bootloader offset) of a published panel parts directory."""
    panel_directory = Path(panel_directory)
    flasher_arguments = json.loads((panel_directory / "flasher_args.json").read_text())
    table = partitions((panel_directory / "partition_table" / "partition-table.bin").read_bytes())
    return flasher_arguments, table, min(int(offset, 16) for offset in flasher_arguments["flash_files"])   # the bootloader is always first


def slot(table, kind, subtype):
    found = [(offset, size) for _, entry_kind, entry_subtype, offset, size in table
             if (entry_kind, entry_subtype) == (kind, subtype)]
    return found[0] if found else None


def sizes(panel_directory):
    """The flash sizes in MB this build serves, smallest first; [] when its table has no ota_0/ota_1 pair."""
    flasher_arguments, table, boot = build(panel_directory)
    if not (slot(table, APP, OTA_0) and slot(table, APP, OTA_1) and slot(table, DATA, OTADATA)):
        return []
    end = max(offset + size for *_, offset, size in table)
    header = header_mb((Path(panel_directory) / flasher_arguments["flash_files"][f"{boot:#x}"]).read_bytes())
    return [size for size in HEADER_SIZES if end <= size * MB and size <= header]


def compose(panel_directory, probe, flash_mb):
    """[(offset, name, bytes, made)] for one flash: the panel's parts by their names, and the parts made here."""
    panel_directory, served = Path(panel_directory), sizes(panel_directory)
    if flash_mb not in served:
        raise Refused(f"{panel_directory.name} does not serve {flash_mb} MB of flash (it serves {served or 'none'})")
    flasher_arguments, table, boot = build(panel_directory)
    (ota_1, ota_1_size), (ota_data, _) = slot(table, APP, OTA_1), slot(table, DATA, OTADATA)
    app = probe_app(probe)
    if len(app) > ota_1_size:
        raise Refused(f"the probe is {len(app)} bytes and ota_1 holds {ota_1_size}")
    parts = []
    for offset, name in ((int(key, 16), relative) for key, relative in flasher_arguments["flash_files"].items()):
        data = (panel_directory / name).read_bytes()
        if offset == boot and flash_mb < header_mb(data):
            parts.append((offset, f"bootloader-{flash_mb}mb.bin", with_header(data, flash_mb), True))
        elif offset not in (ota_1, ota_data):
            parts.append((offset, name, data, False))
    parts += [(ota_1, "probe.bin", app, True), (ota_data, "otadata.bin", otadata(1), True)]
    return sorted(parts)


def flash_image(parts, flash_mb):
    image = bytearray(b"\xff" * (flash_mb * MB))
    for offset, _, data, _ in parts:
        image[offset:offset + len(data)] = data
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="cmd", required=True)
    commands.add_parser("sizes").add_argument("panel")
    image = commands.add_parser("image")
    image.add_argument("panel")
    image.add_argument("probe")
    image.add_argument("--flash", type=int, required=True, help="the board's flash in MB")
    image.add_argument("-o", required=True)
    args = parser.parse_args()
    try:
        if args.cmd == "sizes":
            print(" ".join(map(str, sizes(args.panel))) or "none: no ota_0/ota_1 pair")
            return 0
        parts = compose(args.panel, Path(args.probe).read_bytes(), args.flash)
    except Refused as why:
        print(f"refused: {why}", file=sys.stderr)
        return 1
    Path(args.o).write_bytes(flash_image(parts, args.flash))
    print(f"{args.o}: {args.flash} MB, " + ", ".join(f"{name} at {offset:#x}" for offset, name, _, _ in parts))
    return 0


if __name__ == "__main__":
    sys.exit(main())
