"""What the software decoder's tests read from the pinned decoder, and the pictures they generate.

Nothing of the library is committed: its inputs are read from the fetched source at test time, so a new pin brings its
own. Of its test program (MacOS/JPEGDEC_Test) the five corrupt inputs, the test images and the two corruption loops are
used. Its other checks are not: the full and cropped decode compare sizes only, the grey decode is a timing of a feature
compiled out, the DMA test an option the product never sets, the EXIF thumbnail a feature compiled out.

@req HW-282
"""
import json
import math
import random
import re
import sys
from pathlib import Path

COMPONENT = Path(__file__).resolve().parent.parent
ROOT = COMPONENT.parents[2]
FIXTURES = ROOT / "panel" / "test" / "fixtures" / "jpeg"

sys.path.insert(0, str(ROOT / "tools"))
import fetchdep  # noqa: E402

FIXES = [COMPONENT / "deps" / f"jpegdec-{name}.patch" for name in ("value-bits", "refill")]


def switches(name):
    """One list of decoder_switches.cmake."""
    found = re.search(rf"set\({name}\s+([^)]*)\)", (COMPONENT / "decoder_switches.cmake").read_text())
    if not found:
        sys.exit(f"library_inputs: decoder_switches.cmake sets no {name}")
    return found.group(1).split()


def patched_tree():
    return Path(fetchdep.source_dir(COMPONENT / "deps" / "jpegdec.json"))


def reference_tree(work):
    """The library at the same pin with only its two fixes: the pixels the switched build and its S3 row must give."""
    pin = json.loads((COMPONENT / "deps" / "jpegdec.json").read_text())
    reference = Path(work) / "jpegdec_reference.json"
    reference.write_text(json.dumps({"url": pin["url"], "commit": pin["commit"], "patches": [str(fix) for fix in FIXES]}))
    return Path(fetchdep.source_dir(reference))


def library_pictures(tree):
    """name -> bytes of the library's corrupt inputs and test images, which it keeps as C arrays."""
    corrupt = sorted((tree / "MacOS" / "JPEGDEC_Test" / "JPEGDEC_Test").glob("corrupt*.h"))
    pictures = {}
    for header in corrupt + sorted((tree / "test_images").glob("*.h")):
        arrays = re.findall(r"const\s+uint8_t\s+\w+\s*\[\]\s*(?:PROGMEM\s*)?=\s*\{(.*?)\}\s*;", header.read_text(), re.S)
        if len(arrays) != 1:
            sys.exit(f"library_inputs: {header.name} holds {len(arrays)} byte arrays, not one")
        pictures[header.stem] = bytes(int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]{1,2})", arrays[0]))
    if len(corrupt) < 5 or "tulips" not in pictures:
        sys.exit("library_inputs: the library no longer keeps its test inputs where this reads them")
    return pictures


def segments(jpeg):
    """(marker, body) of each header segment up to the scan."""
    at = 2
    while at + 4 <= len(jpeg):
        marker, length = jpeg[at + 1], int.from_bytes(jpeg[at + 2:at + 4], "big")
        yield marker, jpeg[at + 4:at + 2 + length]
        if marker == 0xDA:
            return
        at += 2 + length


def _code_tables(body):
    """table class and id -> symbol -> (code, bits), from one DHT segment."""
    tables, at = {}, 0
    while at < len(body):
        kind, counts = body[at], body[at + 1:at + 17]
        symbols = iter(body[at + 17:at + 17 + sum(counts)])
        code, table = 0, {}
        for bits, count in enumerate(counts, 1):
            for _ in range(count):
                table[next(symbols)] = (code, bits)
                code += 1
            code <<= 1
        tables[kind] = table
        at += 17 + sum(counts)
    return tables


class _BitWriter:
    def __init__(self):
        self.bytes, self.held, self.count = bytearray(), 0, 0

    def put(self, value, bits):
        self.held = self.held << bits | value
        self.count += bits
        while self.count >= 8:
            self.count -= 8
            self.bytes.append(self.held >> self.count & 0xFF)
            if self.bytes[-1] == 0xFF:
                self.bytes.append(0)
        self.held &= (1 << self.count) - 1

    def finish(self):
        if self.count:
            self.put((1 << (8 - self.count)) - 1, 8 - self.count)
        return bytes(self.bytes)


def _put_value(writer, table, run, value):
    category = abs(value).bit_length()
    writer.put(*table[run << 4 | category])
    writer.put(value if value >= 0 else value + (1 << category) - 1, category)


def _put_block(writer, chooser, direct_table, rest_table, previous):
    """One block of random coefficients, from flat to busy; returns its DC value."""
    level = max(-110, min(110, previous + chooser.randint(-30, 30)))
    _put_value(writer, direct_table, 0, level - previous)
    last = 0
    for position in sorted(chooser.sample(range(1, 64), chooser.choice((0, 1, 2, 5, 5, 16)))):
        run = position - last - 1
        while run > 15:
            writer.put(*rest_table[0xF0])
            run -= 16
        _put_value(writer, rest_table, run, chooser.choice((1, -1)) * chooser.choice((1, 2, 3, 6, 12, 40)))
        last = position
    if last != 63:
        writer.put(*rest_table[0])
    return level


SAMPLINGS = {"420": (0x22, 0x11, 0x11), "422": (0x21, 0x11, 0x11), "444": (0x11, 0x11, 0x11), "grey": (0x11,)}


def _segment(marker, body):
    return bytes((0xFF, marker)) + (len(body) + 2).to_bytes(2, "big") + body


def _fixture_tables():
    """A committed fixture's quantisation and Huffman segments by marker, and its codes."""
    kept, codes = {0xDB: b"", 0xC4: b""}, {}
    for marker, body in segments((FIXTURES / "viewer_420_64x48.jpg").read_bytes()):
        if marker in kept:
            kept[marker] += _segment(marker, body)
        if marker == 0xC4:
            codes.update(_code_tables(body))
    return kept, codes


def generated_picture(width, height, sampling):
    """A baseline JPEG of random coefficients, with the quantisation and Huffman tables of a committed fixture."""
    kept, codes = _fixture_tables()
    factors = SAMPLINGS[sampling]
    frame = bytes((8,)) + height.to_bytes(2, "big") + width.to_bytes(2, "big") + bytes((len(factors),))
    scan = bytes((len(factors),))
    for index, factor in enumerate(factors):
        frame += bytes((index + 1, factor, min(index, 1)))
        scan += bytes((index + 1, 0x11 if index else 0x00))
    scan += bytes((0, 63, 0))
    chooser = random.Random(f"{width}x{height} {sampling}")
    writer, previous = _BitWriter(), [0] * len(factors)
    block_width, block_height = 8 * (factors[0] >> 4), 8 * (factors[0] & 15)
    for _ in range((width + block_width - 1) // block_width * ((height + block_height - 1) // block_height)):
        for index, factor in enumerate(factors):
            table = 1 if index else 0
            for _ in range((factor >> 4) * (factor & 15)):
                previous[index] = _put_block(writer, chooser, codes[table], codes[0x10 | table], previous[index])
    return (b"\xff\xd8" + kept[0xDB] + _segment(0xC0, frame) + kept[0xC4] + _segment(0xDA, scan) + writer.finish()
            + b"\xff\xd9")


# Tiny, not a multiple of a block, rows of an odd number of 8-pixel groups (the unaligned fallback), and the stream sizes.
GENERATED_SIZES = ((1, 1), (7, 9), (8, 8), (16, 16), (17, 15), (31, 33), (63, 65), (100, 75), (321, 241), (477, 261),
                   (320, 240), (480, 264), (480, 480))


def generated_pictures():
    return {f"generated_{sampling}_{width}x{height}": generated_picture(width, height, sampling)
            for width, height in GENERATED_SIZES for sampling in SAMPLINGS}


LONG_CODE_FROM = 5          # zigzag: short codes below it with step 1, 16-bit codes from it on
LONG_CODE_STEP = 32         # large, so a value read short of its low bits is far further off than rounding


def long_code_picture(blocks=16):
    """(JPEG, luminance) of a grey square whose 16-bit codes have values that end past a decoder's 32- or 64-bit window.

    The luminance is the standard's inverse transform of the coefficients written here, not any decoder's answer.
    """
    kept, codes = _fixture_tables()
    zigzag = sorted(((row, column) for row in range(8) for column in range(8)),
                    key=lambda at: (sum(at), at[0] if sum(at) % 2 else at[1]))
    steps = [1 if position < LONG_CODE_FROM else LONG_CODE_STEP for position in range(64)]
    waves = [[math.cos((2 * sample + 1) * frequency * math.pi / 16) * (math.sqrt(0.5) if not frequency else 1)
              for sample in range(8)] for frequency in range(8)]
    side = 8 * blocks
    luminance = bytearray(side * side)
    chooser, writer = random.Random("long codes"), _BitWriter()
    for block in range(blocks * blocks):
        _put_value(writer, codes[0x00], 0, 0)   # the block's average stays
        coefficients = {}
        position = 0
        for _ in range(chooser.randrange(LONG_CODE_FROM)):   # short codes move where the long one falls in the window
            position += 1
            coefficients[position] = chooser.choice((-3, -2, -1, 1, 2, 3))
            _put_value(writer, codes[0x10], 0, coefficients[position])
        run, size = chooser.randint(4, 6), chooser.randint(3, 4)
        assert codes[0x10][run << 4 | size][1] == 16, "the fixture's tables are no longer the standard's"
        position += run + 1
        coefficients[position] = chooser.choice((-1, 1)) * chooser.randrange(1 << (size - 1), 1 << size)
        _put_value(writer, codes[0x10], run, coefficients[position])
        writer.put(*codes[0x10][0])   # end of block
        top, left = 8 * (block // blocks), 8 * (block % blocks)
        for row in range(8):
            for column in range(8):
                total = sum(value * steps[at] * waves[zigzag[at][1]][column] * waves[zigzag[at][0]][row]
                            for at, value in coefficients.items())
                luminance[(top + row) * side + left + column] = max(0, min(255, round(total / 4) + 128))
    frame = bytes((8,)) + side.to_bytes(2, "big") * 2 + bytes((1, 1, 0x11, 0))
    jpeg = (b"\xff\xd8" + _segment(0xDB, bytes((0, *steps))) + _segment(0xC0, frame) + kept[0xC4]
            + _segment(0xDA, bytes((1, 1, 0, 0, 63, 0))) + writer.finish() + b"\xff\xd9")
    return jpeg, bytes(luminance)


def window_pictures():
    """Pictures with the longest blocks, many stuffed zeros or many restart markers. name -> (bytes, whether it is drawn)"""
    kept, codes = _fixture_tables()

    def file(width, height, components, tables, data, interval=0):
        frame = bytes((8,)) + height.to_bytes(2, "big") + width.to_bytes(2, "big") + bytes((len(components),))
        scan = bytes((len(components),))
        for index, factor in enumerate(components):
            frame += bytes((index + 1, factor, 0))
            scan += bytes((index + 1, 0))
        return (b"\xff\xd8" + kept[0xDB] + _segment(0xC0, frame) + tables + _segment(0xDD, interval.to_bytes(2, "big"))
                + _segment(0xDA, scan + bytes((0, 63, 0))) + data + b"\xff\xd9")

    # Every code is used; all ones are the longest code with the longest value.
    longest = (_segment(0xC4, bytes((0x00, *[1] * 11, 2, 0, 0, 0, 0)) + bytes(range(12)) + b"\x0b")
               + _segment(0xC4, bytes((0x10, *[1] * 15, 2)) + bytes(range(1, 17)) + b"\x0f"))
    subsampled, blocks = (0x22, 0x11, 0x11), 160 * 128 // 256 * 6
    bits = blocks * (12 + 11 + 63 * 31)
    ones = b"\xff\0" * (bits // 8) + (bytes((0xFF << (8 - bits % 8) & 0xFF,)) if bits % 8 else b"")
    flat = _BitWriter()
    flat.put(*codes[0x00][0]), flat.put(*codes[0x10][0])
    block = flat.finish()
    restarts = b"".join(block + bytes((0xFF, 0xD0 + at % 8)) for at in range(160 * 128 // 64))
    return {
        "longest-blocks": (file(160, 128, subsampled, longest, ones), True),
        "longest-blocks-and-too-few": (file(160, 128, subsampled, longest, ones[:-4000]), False),
        "stuffed-zeros-alone": (file(800, 480, subsampled, longest, ones), False),
        "markers-alone": (file(800, 480, subsampled, longest, b"\xff\xd0" * 9000), False),
        "a-restart-after-every-block": (file(160, 128, (0x11,), kept[0xC4], restarts[:-2], 1), True),
        "an-end-before-the-picture": (file(800, 480, (0x11,), kept[0xC4], b"\0"), False),
    }


def unsupported_pictures():
    """A drawable picture, and ones whose header names something that is not supported. name -> (bytes, whether it is drawn)"""
    kept, _ = _fixture_tables()
    fixture = (FIXTURES / "viewer_420_64x48.jpg").read_bytes()
    data = fixture[fixture.index(b"\xff\xda") + 14:]

    def file(*samplings, tables=kept[0xDB] + kept[0xC4], frame=0xC0, table=None, components=None, precision=8, scan=(0, 63, 0)):
        entries = b"".join(bytes((index + 1, factor, min(index, 1))) for index, factor in enumerate(samplings))
        chosen = b"".join(bytes((index + 1, (0x11 if index else 0) if table is None else table)) for index in range(len(samplings)))
        count = bytes((len(samplings) if components is None else components,))
        return (b"\xff\xd8" + tables + _segment(frame, bytes((precision, 0, 48, 0, 64)) + count + entries)
                + _segment(0xDA, bytes((len(samplings),)) + chosen + bytes(scan)) + data)

    plain = (0x22, 0x11, 0x11)
    found = {"plain": (file(*plain), True)}
    for name, factors in {"411": (0x41, 0x11, 0x11), "440": (0x12, 0x11, 0x11), "410": (0x42, 0x11, 0x11), "none": (0, 0x11, 0x11),
                          "chroma-as-luma": (0x22, 0x22, 0x22), "chroma-wider": (0x11, 0x21, 0x21), "two-parts": (0x11, 0x11),
                          "four-parts": (0x22, 0x11, 0x11, 0x22)}.items():
        found[f"sampling-{name}"] = (file(*factors), False)
    for count in (0, 2, 4, 5, 255):
        found[f"frame-of-{count}"] = (file(*plain, components=count), False)
    for number in (0x02, 0x20, 0x22, 0x0F, 0xF0, 0xFF):
        found[f"scan-of-table-{number}"] = (file(*plain, table=number), False)
        found[f"progressive-of-table-{number}"] = (file(*plain, table=number, frame=0xC2), False)
    for number in (0x02, 0x04, 0x08, 0x14, 0x20, 0x80, 0xFF):
        found[f"huffman-table-{number}"] = (file(*plain, tables=kept[0xDB] + kept[0xC4] + _segment(0xC4, bytes((number, 1, *[0] * 15, 0)))), False)
    for number in (0x04, 0x0F, 0x20, 0xF0):
        found[f"quantisation-table-{number}"] = (file(*plain, tables=kept[0xDB] + _segment(0xDB, bytes((number, *[1] * 128))) + kept[0xC4]), False)
    found["quantisation-table-cut"] = (file(*plain, tables=_segment(0xDB, bytes((0, *[1] * 40))) + kept[0xC4]), False)
    found["quantisation-table-longer-than-the-file"] = (file(*plain, tables=b"\xff\xdb\xff\xff\x00" + bytes(64)), False)
    found["progressive-grey"] = (file(0x11, frame=0xC2, scan=(0, 5, 0)), False)
    found["progressive"] = (file(*plain, frame=0xC2, scan=(0, 5, 0)), False)
    found["part-of-the-values"] = (file(*plain, scan=(0, 5, 0)), False)
    found["precision-12"] = (file(*plain, precision=12), False)
    found["no-huffman-tables"] = (file(*plain, tables=kept[0xDB]), False)
    return found
