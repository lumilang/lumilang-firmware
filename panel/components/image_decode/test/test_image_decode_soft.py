#!/usr/bin/env python3
"""Build and run test_image_decode_soft.c under AddressSanitizer and UndefinedBehaviorSanitizer.

    python3 panel/components/image_decode/test/test_image_decode_soft.py                 build and run
    python3 panel/components/image_decode/test/test_image_decode_soft.py --fuzz 200000   more mutated pictures
    python3 panel/components/image_decode/test/test_image_decode_soft.py --help          this text

JPEGDEC comes from deps/jpegdec.json through tools/fetchdep.py. Everything runs three times: as this host's compiler
takes it (64-bit bit reader), with the 32-bit path and aligned reads, and with the 32-bit path and unaligned reads as
the ESP32-S3 build sets it. Each build must read the values that end past its bit window: one grey picture is held
against the luminance computed from its coefficients (library_inputs.long_code_picture). The ESP32-S3 setting also
runs the library's own corrupt inputs, test images and corruption loops.

@req HW-282
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parent

sys.path.insert(0, str(HERE))
import library_inputs  # noqa: E402

# Off: JPEGDEC's negative shift in table setup (masked on x86 and Xtensa alike) and the unaligned reads of its x86 path.
FAULT_CHECK_FLAGS = ["-g", "-O1", "-fsanitize=address,undefined", "-fno-sanitize=shift,alignment",
                     "-fno-sanitize-recover=all"]


def thirty_two_bit_headers(source, into):
    """The decoder's sources with the host's 64-bit and unaligned-read choices turned off, as on Xtensa."""
    shutil.copytree(source, into)
    header = into / "JPEGDEC.h"
    text = header.read_text()
    text, widths = re.subn(r"#if defined\(__arm64__\).*(?=\n#define REGISTER_WIDTH 64)", "#if 0", text)
    text, unaligned = re.subn(r"^#define ALLOWS_UNALIGNED\n", "", text, flags=re.MULTILINE)
    if widths != 1 or unaligned < 1:
        sys.exit("test_image_decode_soft: JPEGDEC.h no longer chooses its word width where this expects it")
    header.write_text(text)


def build(work, decoder_sources, name, chip_switches):
    includes = [f"-I{path}" for path in (COMPONENT, COMPONENT / "include")]
    defines = ["-DIMAGE_DECODE_SOFTWARE=1"]
    objects = []
    for source in (HERE / "test_image_decode_soft.c", COMPONENT / "image_decode.c"):
        objects.append(work / f"{name}-{source.stem}.o")
        subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE", *defines, *FAULT_CHECK_FLAGS, *includes,
                        "-c", str(source), "-o", str(objects[-1])], check=True)
    switches = [f"-D{switch}" for switch in library_inputs.switches("IMAGE_DECODE_SOFT_SWITCHES")]
    for source in (COMPONENT / "image_decode_soft.cpp", HERE / "library_direct.cpp"):
        objects.append(work / f"{name}-{source.stem}.o")
        subprocess.run(["c++", "-D__LINUX__", "-DNO_SIMD", "-w", *library_inputs.switches("IMAGE_DECODE_SOFT_OPTIONS"),
                        *defines, *switches, *chip_switches, *FAULT_CHECK_FLAGS, *includes, f"-I{decoder_sources}", "-c",
                        str(source), "-o", str(objects[-1])], check=True)
    program = work / name
    subprocess.run(["c++", *FAULT_CHECK_FLAGS, *map(str, objects), "-o", str(program)], check=True)
    return program


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--fuzz", type=int, default=4000, metavar="ROUNDS")
    arguments = parser.parse_args()
    source = library_inputs.patched_tree() / "src"
    with tempfile.TemporaryDirectory() as temporary:
        work = Path(temporary)
        narrow = work / "narrow"
        thirty_two_bit_headers(source, narrow)
        library = work / "library"
        library.mkdir()
        pictures = library_inputs.library_pictures(library_inputs.reference_tree(work))
        for name, jpeg in pictures.items():
            (library / f"{name}.jpg").write_bytes(jpeg)
        (library / "names.txt").write_text("".join(f"{name}\n" for name in pictures))
        reference = work / "reference"
        reference.mkdir()
        for suffix, data in zip((".jpg", ".luminance"), library_inputs.long_code_picture()):
            (reference / f"long_codes{suffix}").write_bytes(data)
        sized = library_inputs.generated_pictures()
        for name, jpeg in sized.items():
            (reference / f"{name}.jpg").write_bytes(jpeg)
        (reference / "sizes.txt").write_text("".join(f"{name}.jpg\n" for name in sized) + "\0")
        for name, (jpeg, drawn) in (library_inputs.window_pictures() | library_inputs.unsupported_pictures()).items():
            (reference / f"{'drawn' if drawn else 'refused'}-{name}.jpg").write_bytes(jpeg)
        (reference / "blocks.txt").write_text("".join(f"{path.name}\n" for prefix in ("drawn", "refused")
                                                     for path in sorted(reference.glob(f"{prefix}-*.jpg"))) + "\0")
        # What the esp32s3 build adds to the switches, less the vector rows, which only that chip runs.
        unaligned = [f"-D{switch}" for switch in library_inputs.switches("IMAGE_DECODE_SOFT_S3_SWITCHES")
                     if switch != "JPEGDEC_S3_ROWS"]
        failed = 0
        for decoder_sources, name, chip_switches in ((source, "host", []), (narrow, "32-bit-aligned", []),
                                                     (narrow, "as-on-the-esp32s3", unaligned)):
            print(f"== {name}", flush=True)
            program = build(work, decoder_sources, name, chip_switches)
            extra = [str(library)] if name == "as-on-the-esp32s3" else []
            failed |= subprocess.run([str(program), str(library_inputs.FIXTURES), str(reference), str(arguments.fuzz),
                                      *extra]).returncode
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
