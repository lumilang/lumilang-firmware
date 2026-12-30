#!/usr/bin/env python3
"""Build s3_decoder for esp32s3 and run it in QEMU; run it after any change of the decoder's pin or patch.

    python3 panel/components/image_decode/test/s3_decoder/run_qemu.py          needs an exported ESP-IDF
    python3 panel/components/image_decode/test/s3_decoder/run_qemu.py --help   this text

The decoder as the component builds it for the esp32s3, vector row and all, must give the pixels of the library's plain C
with only the value-bit fix (library_inputs.reference_tree) over the committed fixtures, the library's test images and
generated pictures; it must call the vector row for 4:2:2 and 4:2:0 at the stream sizes (the fallback is silent, and the
program shows that its check notices one); the row alone must match the C for every (Y, Cb, Cr); and the library's
corrupt inputs and part of its corruption loops must decode alike.

@req HW-282
"""
import argparse
import glob
import os
import re
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import library_inputs  # noqa: E402

COMPARE, REFUSE, CORRUPT = 0, 1, 2
EXPECTED = ["CONTROL", "CORRUPT", "EXHAUSTIVE", "RANDOM", "TABLES", "VECTOR", "WHOLE"]
EMULATOR_SECONDS = 600


def entries(library_tree):
    """(name, kind, whether the product must take it, bytes) of every picture the program reads."""
    for name, jpeg in sorted(library_inputs.generated_pictures().items()):
        yield name, COMPARE, True, jpeg
    for path in sorted(library_inputs.FIXTURES.glob("*.jpg")):
        refused = path.stem.startswith("progressive")
        yield path.stem, REFUSE if refused else COMPARE, not refused, path.read_bytes()
    for name, jpeg in library_inputs.library_pictures(library_tree).items():
        # These three have a plain header; the others carry EXIF, which the product refuses.
        yield name, CORRUPT if name.startswith("corrupt") else COMPARE, name in ("tulips", "sciopero", "st_peters"), jpeg


def write_blob(path, pictures):
    head = struct.pack("<I", len(pictures))
    entry = struct.Struct("<32sIIII")
    offset = len(head) + entry.size * len(pictures)
    table, data = b"", b""
    for name, kind, taken, jpeg in pictures:
        table += entry.pack(name.encode()[:31], kind, taken, offset + len(data), len(jpeg))
        data += jpeg
    path.write_bytes(head + table + data)


def step(command, **options):
    done = subprocess.run(command, capture_output=True, text=True, **options)
    if done.returncode:
        sys.exit(f"s3_decoder: {command[0]} failed\n{done.stdout[-4000:]}{done.stderr[-2000:]}")


def emulator():
    roots = (os.environ.get("IDF_TOOLS_PATH", os.path.expanduser("~/.espressif")), "/opt/esp")
    found = sorted(path for root in roots for path in glob.glob(f"{root}/tools/qemu-xtensa/*/qemu/bin/qemu-system-xtensa"))
    if not found:
        sys.exit("s3_decoder: no qemu-system-xtensa (idf_tools.py install qemu-xtensa)")
    return found[-1]


def run(flash):
    process = subprocess.Popen([emulator(), "-nographic", "-M", "esp32s3", "-m", "8M", "-drive",
                                f"file={flash},if=mtd,format=raw"],
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True,
                               errors="replace")
    watchdog = threading.Timer(EMULATOR_SECONDS, process.kill)
    watchdog.start()
    results, ended = {}, False
    try:
        for line in process.stdout:
            found = re.match(r"@@(\w+).* wrong (\d+)", line)
            if found:
                results[found.group(1)] = int(found.group(2))
            if line.startswith("@@") or "Guru Meditation" in line or "abort()" in line:
                print(line.rstrip(), flush=True)
            ended = line.startswith("@@END")
            if ended or "Guru Meditation" in line or "abort()" in line:
                break
    finally:
        watchdog.cancel()
        process.kill()
        process.wait()
    if not ended or sorted(results) != EXPECTED or any(results.values()):
        sys.exit(f"s3_decoder: not proven: {results}")


def main():
    argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter).parse_args()
    with tempfile.TemporaryDirectory() as temporary:
        work = Path(temporary)
        tree = library_inputs.reference_tree(work)
        write_blob(work / "pictures.bin", list(entries(tree)))
        environment = {**os.environ, "S3_DECODER_PICTURES": str(work / "pictures.bin"),
                       "S3_DECODER_PLAIN_SOURCE": str(tree / "src")}
        build = work / "build"
        step(["idf.py", "-C", str(HERE), "-B", str(build), f"-DSDKCONFIG={build}/sdkconfig", "build"], env=environment)
        step(["esptool", "--chip", "esp32s3", "merge-bin", "--pad-to-size", "4MB", "-o", "flash.bin", "@flash_args"],
             cwd=build)
        run(build / "flash.bin")
    print("s3_decoder: OK")


if __name__ == "__main__":
    main()
