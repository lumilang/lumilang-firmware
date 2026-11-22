#!/usr/bin/env python3
"""tools/fontshare.py: pooling keeps every glyph's picture and shrinks the bytes; every committed face is pooled, a raw one is not.

@req UI-177
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fontshare  # noqa: E402
import pixelpool  # noqa: E402

# Pictures: "b" inside "a"; "c" starts where "a" ends; "d" is a repeat of "c"; one empty glyph.
WHOLE, INSIDE, CONTINUATION = bytes([1, 2, 3, 4, 5, 6]), bytes([3, 4, 5]), bytes([6, 7, 8])
FACE = """static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {
    /* a */
    0x1, 0x2, 0x3, 0x4, 0x5, 0x6,

    /* b */
    0x3, 0x4, 0x5,

    /* c */
    0x6, 0x7, 0x8,

    /* d */
    0x6, 0x7, 0x8
};

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {
    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,
    {.bitmap_index = 0, .adv_w = 9, .box_w = 6, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 6, .adv_w = 9, .box_w = 3, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 9, .adv_w = 9, .box_w = 3, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 12, .adv_w = 9, .box_w = 3, .box_h = 8, .ofs_x = 0, .ofs_y = 0},
    {.bitmap_index = 15, .adv_w = 9, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0}
};
    .bpp = 1,
"""


def decoded(text):
    """Each glyph's (box, picture) by a reader of the text that does not use fontshare: bitmap_index, box, bytes."""
    body = re.sub(r"/\*.*?\*/", "", text.split("glyph_bitmap[] = {")[1].split("};")[0], flags=re.S)
    data = bytes(int(value, 16) for value in re.findall(r"0x[0-9a-fA-F]+", body))
    return [(int(width), int(height), data[int(start):int(start) + (int(width) * int(height) + 7) // 8])
            for start, width, height in re.findall(r"\.bitmap_index = (\d+), \.adv_w = \d+, \.box_w = (\d+), \.box_h = (\d+)", text)]


def test_pool_keeps_pictures():
    pooled = fontshare.pool(FACE)
    assert decoded(pooled) == decoded(FACE)
    assert pixelpool.superstring([WHOLE, INSIDE, CONTINUATION, CONTINUATION], True) == bytes(range(1, 9))
    assert ".bitmap_index = 2, .adv_w = 9, .box_w = 3" in pooled   # b sits inside a
    assert fontshare.pool(pooled) == pooled


def test_a_wrong_index_is_seen():
    pooled = fontshare.pool(FACE).replace(".bitmap_index = 2, ", ".bitmap_index = 3, ")
    assert decoded(pooled) != decoded(FACE)
    assert not fontshare.is_pooled(pooled)


def test_a_raw_face_is_not_pooled():
    assert not fontshare.is_pooled(FACE)
    assert fontshare.is_pooled(fontshare.pool(FACE))


def raw_face(text):
    """`text` as lv_font_conv writes it: every picture at its own start, one after the other, no mark."""
    found, index, starts = fontshare.pictures(text), 0, []
    for picture in found:
        starts.append(index)
        index += len(picture)
    where = iter(starts)
    text = fontshare.GLYPH.sub(lambda match: f".bitmap_index = {next(where)}" + match.group(2), text)
    body = ",\n".join("0x%02x" % byte for byte in b"".join(found))
    return fontshare.BITMAP.sub(lambda block: block.group(1) + body + block.group(2), text, count=1)


def test_the_double_size_font_tool_compares_pictures_through_the_pool():
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "plugin" / "host" / "render" / "hidpi"))
    import mkfonts
    committed = (fontshare.THEME / "icons_fill_24.c").read_text()
    raw = raw_face(committed)
    assert fontshare.pictures(raw) == fontshare.pictures(committed) and not fontshare.is_pooled(raw)
    assert mkfonts.glyphs(raw) == mkfonts.glyphs(committed)
    changed = raw.replace("glyph_bitmap[] = {\n0x", "glyph_bitmap[] = {\n0xff,\n0x", 1)   # every picture moves one byte
    assert mkfonts.glyphs(changed) != mkfonts.glyphs(committed)


def test_committed_faces_are_pooled():
    assert fontshare.main(["--check"]) == 0


def test_the_icon_faces_are_pooled():
    assert {"icons_fill_24", "icons_regular_24"} <= set(fontshare.POOLED)


if __name__ == "__main__":
    for name, test in sorted(globals().items()):
        if name.startswith("test_"):
            test()
            print(f"ok {name}")
