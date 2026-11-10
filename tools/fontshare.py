#!/usr/bin/env python3
"""The Hearth text faces keep each kerning class map once: a face whose map repeats another's byte for byte points at it.

    fontshare.py [--check]

lv_font_conv writes every face's left and right class maps (glyph id -> kern class) into the face, and faces cut from
one family over one glyph set often carry the same map. This keeps the map in the first face of FACES that has it
(made non-static) and turns the others into an extern pointing there, so each map sits in flash once. Run it after
lv_font_conv writes a face again; --check exits 1 while a repeated map is still defined twice. FACES starts with the
faces panel/test/lvglcmp/build.py's raw arm links (title, body, label), so a map's home is linked wherever its users
are. Only the class maps move: the bitmaps, glyph metrics and cmaps lumilang/glyphcheck.py and the 2x faces read stay.
"""
import argparse
import re
import sys
import zlib
from pathlib import Path

THEME = Path(__file__).resolve().parent.parent / "lumilang" / "engine" / "theme"
FACES = ("hearth_title_22", "hearth_body_17", "hearth_label_14", "hearth_caption_12")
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


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="exit 1 while a repeated map is defined twice")
    arguments = parser.parse_args(argv)
    texts = {face: (THEME / f"{face}.c").read_text() for face in FACES}
    result = shared(texts)
    stale = [face for face, text in result.items() if text != texts[face]]
    if arguments.check:
        for face in stale:
            print(f"fontshare: theme/{face}.c repeats a kerning class map; run python3 tools/fontshare.py")
        return 1 if stale else 0
    for face in stale:
        (THEME / f"{face}.c").write_text(result[face])
        print(f"fontshare: wrote theme/{face}.c")
    return 0


if __name__ == "__main__":
    sys.exit(main())
