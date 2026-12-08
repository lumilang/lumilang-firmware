#!/usr/bin/env python3
"""android_sizes - the Android app's native libraries per ABI, and the APK, for the size report. @req CAP-7

    python3 tools/android_sizes.py measure --apk FILE [--out FILE]   every lib/<ABI>/*.so in the APK: .text, .rodata, the whole file
    python3 tools/android_sizes.py selftest

Records (tools/sizerecords.py): chip `android-<ABI>`, part the library, metrics library_text, library_rodata and library_file, and
apk_file on chip `android`. --out writes them as {"schema": 1, "measured": [], "android": [...]}, the file the size report job
(tools/sizereport.py) reads beside the chips' and charges to no gate.
"""
import argparse
import json
import struct
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sizerecords  # noqa: E402

SCHEMA = 1


def elf_sections(data):
    """{section name: size} of an ELF file's bytes, 32-bit or 64-bit, little-endian (every Android ABI)."""
    if data[:4] != b"\x7fELF" or data[5] != 1:
        raise ValueError("not a little-endian ELF file")
    wide = data[4] == 2
    offset, entry_size, count, names_index = (struct.unpack_from("<Q", data, 0x28)[0], *struct.unpack_from("<3H", data, 0x3A)) if wide \
        else (struct.unpack_from("<I", data, 0x20)[0], *struct.unpack_from("<3H", data, 0x2E))
    layout = "<I20xQQ" if wide else "<I12xII"   # sh_name, then sh_offset and sh_size
    headers = [struct.unpack_from(layout, data, offset + index * entry_size) for index in range(count)]
    names = data[headers[names_index][1]:][:headers[names_index][2]]
    return {names[name:names.index(b"\0", name)].decode(): size for name, _, size in headers}


def apk_records(apk):
    """The records of an APK: per `lib/<ABI>/<library>.so` its .text, .rodata and file bytes, and the APK's own bytes."""
    records = [sizerecords.record("android", "apk_file", Path(apk).stat().st_size)]
    with zipfile.ZipFile(apk) as archive:
        for member in sorted(archive.namelist()):
            folder, _, library = member.rpartition("/")
            if not (folder.startswith("lib/") and library.endswith(".so")):
                continue
            data, chip = archive.read(member), "android-" + folder.split("/")[1]
            sections = elf_sections(data)
            records += [sizerecords.record(chip, "library_text", sections.get(".text", 0), part=library),
                        sizerecords.record(chip, "library_rodata", sections.get(".rodata", 0), part=library),
                        sizerecords.record(chip, "library_file", len(data), part=library)]
    return records


def command_measure(arguments):
    records = apk_records(arguments.apk)
    if not any(row["metric"] == "library_text" for row in records):
        print(f"android_sizes: {arguments.apk} ships no native library", file=sys.stderr)
        return 1
    if arguments.out:
        Path(arguments.out).parent.mkdir(parents=True, exist_ok=True)
        Path(arguments.out).write_text(json.dumps({"schema": SCHEMA, "measured": [], "android": records}, indent=0))
    print(sizerecords.render(records))
    return 0


def _elf(wide, sections):
    """A made-up ELF file holding only section headers: {name: size}, the names table last."""
    names = b"\0" + b"".join(name.encode() + b"\0" for name in sections) + b".shstrtab\0"
    header_size, entry_size = (0x40, 0x40) if wide else (0x34, 0x28)
    entries, name_at = [b"\0" * entry_size], 1
    for name, size in [*sections.items(), (".shstrtab", len(names))]:
        offset = header_size if name == ".shstrtab" else 0
        body = struct.pack("<I20xQQ", name_at, offset, size) if wide else struct.pack("<I12xII", name_at, offset, size)
        entries.append(body.ljust(entry_size, b"\0"))
        name_at += len(name) + 1
    table = header_size + len(names)
    head = b"\x7fELF" + bytes([2 if wide else 1, 1])
    head = head.ljust(0x28 if wide else 0x20, b"\0") + (struct.pack("<Q", table) if wide else struct.pack("<I", table))
    head = head.ljust(0x3A if wide else 0x2E, b"\0") + struct.pack("<3H", entry_size, len(entries), len(entries) - 1)
    return head.ljust(header_size, b"\0") + names + b"".join(entries)


def selftest():
    wide, narrow = _elf(True, {".text": 700, ".rodata": 300, ".data": 5}), _elf(False, {".text": 500, ".rodata": 200})
    with tempfile.TemporaryDirectory() as directory:
        apk = Path(directory, "panel.apk")
        with zipfile.ZipFile(apk, "w") as archive:
            archive.writestr("lib/arm64-v8a/libpanel2x.so", wide)
            archive.writestr("lib/armeabi-v7a/libpanel.so", narrow)
            archive.writestr("assets/broker.txt", "none")
        found = {(row["chip"], row["metric"], row.get("part")): row["head"] for row in apk_records(apk)}
        apk_bytes = apk.stat().st_size
    cases = [
        ("a 64-bit and a 32-bit library are measured per ABI from their section headers, and the APK whole",
         found == {("android", "apk_file", None): apk_bytes,
                   ("android-arm64-v8a", "library_text", "libpanel2x.so"): 700, ("android-arm64-v8a", "library_rodata", "libpanel2x.so"): 300,
                   ("android-arm64-v8a", "library_file", "libpanel2x.so"): len(wide),
                   ("android-armeabi-v7a", "library_text", "libpanel.so"): 500, ("android-armeabi-v7a", "library_rodata", "libpanel.so"): 200,
                   ("android-armeabi-v7a", "library_file", "libpanel.so"): len(narrow)}),
    ]
    bad = [name for name, ok in cases if not ok]
    for name in bad:
        print(f"BAD {name}")
    print(f"android_sizes selftest: {len(cases) - len(bad)}/{len(cases)} ok")
    return 1 if bad else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    measure = commands.add_parser("measure", help="the native libraries an APK ships, per ABI, and the APK itself")
    measure.add_argument("--apk", required=True)
    measure.add_argument("--out", help="write the records for the size report job")
    commands.add_parser("selftest")
    arguments = parser.parse_args(argv)
    return selftest() if arguments.command == "selftest" else command_measure(arguments)


if __name__ == "__main__":
    sys.exit(main())
