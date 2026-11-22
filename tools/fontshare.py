#!/usr/bin/env python3
"""The generated faces keep each byte once: a kerning map another face repeats, and a glyph picture another glyph holds.

    fontshare.py [--check]

lv_font_conv writes every face's left and right class maps (glyph id -> kern class) into the face, and faces cut from
one family over one glyph set often carry the same map. This keeps the map in the first face of FACES that has it
(made non-static) and turns the others into an extern pointing there, so each map sits in flash once. FACES starts with
the faces panel/test/lvglcmp/build.py's raw arm links (title, body, label), so a map's home is linked wherever its users
are.

A glyph's picture is the bytes at its bitmap_index for as many as its box needs, so every face of POOLED (Hearth's
text and icon faces and the 1 bpp mono faces) lays its pictures out with tools/pixelpool.py, which the MDI icons share:
a picture another holds, or whose start another's end holds (the blank rows and columns around ink), points into that
one. Pixels are the same; only bitmap_index and the glyph_bitmap bytes change, never an advance, a box or a cmap. Each
face stays self-contained. The glyph_bitmap comment carries the crc32 of the pictures, which is how --check tells a
pooled face from one lv_font_conv wrote again, in 0.1 s and without solving.

Run it after lv_font_conv writes a face again (solving takes seconds a face); --check exits 1 while a face is not in
this form. hidpi/mkfonts.py compares the regenerated 1x face's pictures through fontshare.pictures().

@req UI-177
"""
import argparse
import re
import sys
import zlib
from pathlib import Path

import pixelpool

THEME = Path(__file__).resolve().parent.parent / "lumilang" / "engine" / "theme"
FACES = ("hearth_title_22", "hearth_body_17", "hearth_label_14", "hearth_caption_12")
POOLED = FACES + ("hearth_display_62", "hearth_numeral_44", "icons_fill_24", "icons_regular_24", "mono_d_display_64", "mono_d_numeral_32",
                  "mono_d_title_22", "mono_d_body_18", "mono_d_label_14", "mono_d_caption_12")
SUFFIX = {"left": "klc", "right": "krc"}
# A map as lv_font_conv writes it, as its home keeps it, or as an extern to another face's (with the crc32 of the
# bytes it borrowed, so a home written again with another map is refused rather than handed on).
BLOCK = re.compile(r"/\*Map glyph_ids to kern (left|right) classes(?:[^\n]*crc32 ([0-9a-f]{8}))?[^\n]*\*/\n"
                   r"(?:(?:static )?const uint8_t (\w+)\[\] =\n\{\n(.*?)\n\};|extern const uint8_t (\w+)\[\];)", re.S)


def crc(values):
    return "%08x" % zlib.crc32(bytes(values))


def read_maps(texts):
    """{(face, side): (bytes, body text)}, an extern resolved to the face that defines its map."""
    own, borrowed, checks = {}, {}, {}
    for face, text in texts.items():
        for match in BLOCK.finditer(text):
            side, checksum, name, body, referenced = match.groups()
            if name is not None:
                own[name] = (tuple(int(value) for value in re.findall(r"-?\d+", body)), body)
            borrowed[face, side] = name or referenced
            if referenced:
                checks[face, side] = checksum
    missing = [name for name in borrowed.values() if name not in own]
    if missing:
        sys.exit(f"fontshare: {', '.join(sorted(set(missing)))} defined by no face of FACES")
    for (face, side), checksum in checks.items():
        if checksum != crc(own[borrowed[face, side]][0]):
            sys.exit(f"fontshare: theme/{face}.c shares a {side} class map its owner face no longer holds; "
                     f"regenerate theme/{face}.c too")
    return {key: own[name] for key, name in borrowed.items()}


def shared(texts):
    """Each face's text with every repeated map defined once, in the first face of FACES that has it."""
    maps = read_maps(texts)
    home = {}
    for face in FACES:
        for side in SUFFIX:
            if (face, side) in maps:
                home.setdefault((side, maps[face, side][0]), face)

    def block(face, match):
        side = match.group(1)
        values, body = maps[face, side]
        owner = home[side, values]
        name = f"{owner}_{SUFFIX[side]}"
        users = [user for user in FACES if user != owner and maps.get((user, side), (None,))[0] == values]
        if owner != face:
            return (f"/*Map glyph_ids to kern {side} classes: {owner}'s, crc32 {crc(values)} (tools/fontshare.py)*/\n"
                    f"extern const uint8_t {name}[];")
        if users:
            return (f"/*Map glyph_ids to kern {side} classes, {', '.join(users)} point here (tools/fontshare.py)*/\n"
                    f"const uint8_t {name}[] =\n{{\n{body}\n}};")
        return f"/*Map glyph_ids to kern {side} classes*/\nstatic const uint8_t {name}[] =\n{{\n{body}\n}};"

    out = {}
    for face, text in texts.items():
        text = BLOCK.sub(lambda match, face=face: block(face, match), text)
        for side, suffix in SUFFIX.items():
            if (face, side) in maps:
                owner = home[side, maps[face, side][0]]
                text = re.sub(rf"(\.{side}_class_mapping\s*=\s*)\w+,", rf"\g<1>{owner}_{suffix},", text)
        out[face] = text
    return out


BITMAP = re.compile(r"(glyph_bitmap\[\] = \{\n).*?(\n\};)", re.S)
GLYPH = re.compile(r"\.bitmap_index = (\d+)(, \.adv_w = \d+, \.box_w = (\d+), \.box_h = (\d+))")
MARK = re.compile(r"/\* pictures crc32 ([0-9a-f]{8}) of \d+ glyphs")


def pictures(text):
    """Each glyph's picture as a reader of its bitmap_index and box finds it; b"" for a glyph with no pixels."""
    bits_per_pixel = int(re.search(r"\.bpp = (\d+)", text).group(1))
    data = bytes(int(value, 16) for value in re.findall(r"0x[0-9a-fA-F]+", re.sub(r"/\*.*?\*/", "", BITMAP.search(text).group(0), flags=re.S)))
    found = []
    for match in GLYPH.finditer(text):
        start, length = int(match.group(1)), (int(match.group(3)) * int(match.group(4)) * bits_per_pixel + 7) // 8
        if start + length > len(data):
            sys.exit("fontshare: a glyph reaches past its glyph_bitmap")
        found.append(data[start:start + length])
    return found


def is_pooled(text):
    """Whether the face carries the mark this tool writes and its pictures still read as the bytes the mark counts."""
    mark = MARK.search(text)
    return bool(mark) and mark.group(1) == crc(b"".join(pictures(text)))


def pool(text):
    """`text` with its glyph_bitmap laid out by pixelpool.layout() and every bitmap_index pointing into it; a face already
    in that form comes back as it is."""
    if is_pooled(text):
        return text
    found = pictures(text)
    pooled, starts = pixelpool.layout(found, thorough=True)
    where = iter(starts)
    text = GLYPH.sub(lambda match: f".bitmap_index = {next(where)}" + match.group(2), text)
    rows = ",\n".join("    " + ", ".join(f"0x{byte:02x}" for byte in pooled[row:row + 16]) for row in range(0, len(pooled), 16))
    note = f"    /* pictures crc32 {crc(b''.join(found))} of {len(found)} glyphs, each stored once, overlapping where bytes agree (tools/fontshare.py) */\n"
    return BITMAP.sub(lambda block: block.group(1) + note + rows + block.group(2), text, count=1)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="exit 1 while a face repeats a map or does not keep its pictures once")
    arguments = parser.parse_args(argv)
    texts = {face: (THEME / f"{face}.c").read_text() for face in POOLED}
    result = {face: pool(text) for face, text in {**texts, **shared({face: texts[face] for face in FACES})}.items()}
    stale = [face for face, text in result.items() if text != texts[face]]
    if arguments.check:
        for face in stale:
            print(f"fontshare: theme/{face}.c repeats a map or its pictures are not stored once; run python3 tools/fontshare.py")
        return 1 if stale else 0
    for face in stale:
        (THEME / f"{face}.c").write_text(result[face])
        print(f"fontshare: wrote theme/{face}.c")
    return 0


if __name__ == "__main__":
    sys.exit(main())
