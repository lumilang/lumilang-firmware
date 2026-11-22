#!/usr/bin/env python3
"""The 1 bpp faces a mono (e-paper) panel draws by default, instead of the 96/255 cut (UI-96).

    monofonts.py [--only NAME] [--report]

Writes lumilang/engine/theme/mono_*.c, one face per row of FACES, from the designers'
BDF bitmaps at their native sizes, copied bit for bit and never scaled:
  text     Terminus-DF (Terminus with a capital sharp s, U+1E9E, drawn here in its
           style; renamed, since "Terminus Font" is an OFL Reserved Font Name);
  numbers  Spleen's digits, for numbers and clocks.
Sources come from panel/main/deps/{terminus,spleen}.json through
tools/fetchdep.py; each table's banner carries its font's copyright and licence.
The pictures are then pooled by tools/fontshare.py, as `fontshare.py --check` expects.
--report prints, per face, the codepoints its range asks for that it lacks, the
German letters and quotes it lacks, and the stem width of l and H.
@req UI-96
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
THEME = ROOT / "lumilang" / "engine" / "theme"
DEPS = ROOT / "panel" / "main" / "deps"
sys.path.insert(0, str(ROOT / "tools"))
import fetchdep  # noqa: E402
import fontshare  # noqa: E402

TEXT = "0x20-0x7E,0xA0-0xFF,0x2013-0x2014,0x2018-0x201D,0x2022,0x2026,0x20AC"
TEXT_DE = TEXT + ",0x201E,0x1E9E"
DIGITS = "0x30-0x39,0x3A,0x2E,0x2C,0x2D,0x2013,0xB0,0x25,0x2B,0x20"
GERMAN = "ÄÖÜäöüßẞ„“‚‘’–—…€"
TER = "terminus-font-4.49.1/"
NOTICE = {
    "terminus-df": "Terminus-DF, modified from Terminus Font 4.49.1 (adds U+1E9E), Copyright (C) 2020 Dimitar "
                   "Toshkov Zhekov, SIL Open Font License 1.1; not the Reserved Font Name \"Terminus Font\"",
    "spleen": "Spleen 2.2.0, Copyright (c) 2018-2026 Frederic Cambus, BSD-2-Clause",
}

# name: ((pin, file in it), range, notice)
FACES = {
    "mono_d_display_64": (("spleen", "spleen-2.2.0/spleen-32x64.bdf"), DIGITS, "spleen"),
    "mono_d_numeral_32": (("spleen", "spleen-2.2.0/spleen-16x32.bdf"), DIGITS, "spleen"),
    "mono_d_title_22": (("terminus", TER + "ter-u22b.bdf"), TEXT_DE, "terminus-df"),
    "mono_d_body_18": (("terminus", TER + "ter-u18b.bdf"), TEXT_DE, "terminus-df"),
    "mono_d_label_14": (("terminus", TER + "ter-u14n.bdf"), TEXT_DE, "terminus-df"),
    "mono_d_caption_12": (("terminus", TER + "ter-u12n.bdf"), TEXT_DE, "terminus-df"),
}

# Terminus-DF's capital sharp s per size, drawn on Terminus' own B and ss: cap height, baseline up.
SHARP_S = {
    "ter-u12n.bdf": ["#####.", "#...#.", "#..#..", "#.##..", "#...#.", "#...#.", "##..#.", "#.##.."],
    "ter-u14n.bdf": [".######.", ".#....#.", ".#...#..", ".#..#...", ".#.###..", ".#....#.", ".#....#.",
                     ".#....#.", ".##...#.", ".#.###.."],
    "ter-u18b.bdf": [".########.", ".##....##.", ".##...##..", ".##..##...", ".##.####..", ".##....##.",
                     ".##....##.", ".##....##.", ".##....##.", ".##....##.", ".###...##.", ".##.####.."],
    "ter-u22b.bdf": [".#########.", ".##.....##.", ".##....##..", ".##...##...", ".##..##....", ".##.#####..",
                     ".##.....##.", ".##.....##.", ".##.....##.", ".##.....##.", ".##.....##.", ".##.....##.",
                     ".###...##..", ".##.####..."],
}


def codepoints(ranges):
    out = []
    for part in ranges.split(","):
        a, _, b = part.partition("-")
        out += range(int(a, 16), int(b or a, 16) + 1)
    return out


def dep(name):
    return fetchdep.source_dir(DEPS / f"{name}.json")


# ---- BDF bitmaps, bit for bit -----------------------------------------

def read_bdf(path):
    """{codepoint: (dwidth, w, h, xoff, yoff, rows as ints, MSB = left)}, ascent, descent."""
    glyph, props = {}, {}
    cur = None
    lines = iter(path.read_text(encoding="latin-1").splitlines())
    for line in lines:
        k, _, v = line.partition(" ")
        if k in ("FONT_ASCENT", "FONT_DESCENT"):
            props[k] = int(v)
        elif k == "STARTCHAR":
            cur = {}
        elif k == "ENCODING":
            cur["cp"] = int(v.split()[0])
        elif k == "DWIDTH":
            cur["dw"] = int(v.split()[0])
        elif k == "BBX":
            cur["bbx"] = tuple(int(x) for x in v.split())
        elif k == "BITMAP":
            w, h = cur["bbx"][:2]
            nbits = (w + 7) // 8 * 8
            rows = [int(next(lines), 16) >> (nbits - w) for _ in range(h)]
            if cur["cp"] >= 0:
                glyph[cur["cp"]] = (cur["dw"],) + cur["bbx"] + (rows,)
    return glyph, props["FONT_ASCENT"], props["FONT_DESCENT"]


def crop(w, h, xo, yo, rows):
    """The glyph box shrunk to its ink, so blank rows and columns cost no flash."""
    ink = [i for i, r in enumerate(rows) if r]
    if not ink:
        return 0, 0, 0, 0, []
    top, bot = ink[0], ink[-1]
    rows = rows[top:bot + 1]
    allbits = 0
    for r in rows:
        allbits |= r
    right = (allbits & -allbits).bit_length() - 1          # blank columns on the right
    left = w - allbits.bit_length()                          # blank columns on the left
    nw = w - left - right
    return nw, len(rows), xo + left, yo + (h - 1 - bot), [r >> right for r in rows]


CHARACTER_MAP_BYTES = 24   # sizeof(lv_font_fmt_txt_cmap_t) on the 32-bit chips; a SPARSE entry is 2


def character_map_runs(points):
    """(start, end, sparse) slices of the sorted `points` as the fewest cmap bytes; pieces never overlap, spans fit uint16."""
    best = [(0, 0, None)] + [None] * len(points)   # best[end]: (bytes, pieces, (start, sparse)) for points[:end]
    for end in range(1, len(points) + 1):
        for start in range(end):
            if points[end - 1] - points[start] > 0xFFFF:   # LVGL's range_length and list offsets are uint16
                continue
            sparse = points[end - 1] - points[start] != end - 1 - start
            cost = (best[start][0] + CHARACTER_MAP_BYTES + (2 * (end - start) if sparse else 0), best[start][1] + 1)
            if best[end] is None or cost < best[end][:2]:
                best[end] = cost + ((start, sparse),)
    pieces, end = [], len(points)
    while end:
        start, sparse = best[end][2]
        pieces.append((start, end, sparse))
        end = start
    return pieces[::-1]


def emit(name, opts, notice, line_height, base_line, glyph_list):
    """lv_font_conv's own --format lvgl layout at 1 bpp, no compression, no kerning."""
    bits, dsc, cps = [], [], []
    idx = 0
    for cp, (adv, w, h, xo, yo, rows) in glyph_list:
        stream = []
        for r in rows:
            stream += [(r >> (w - 1 - x)) & 1 for x in range(w)]
        data = [int("".join(map(str, stream[i:i + 8])).ljust(8, "0"), 2) for i in range(0, len(stream), 8)]
        ch = chr(cp).replace("\\", "\\\\").replace('"', '\\"') if cp > 0x20 else " "
        bits.append(f"    /* U+{cp:04X} \"{ch}\" */\n" + "".join(
            "    " + ", ".join(f"0x{b:x}" for b in data[i:i + 8]) + ",\n" for i in range(0, len(data), 8)))
        dsc.append(f"    {{.bitmap_index = {idx}, .adv_w = {adv * 16}, .box_w = {w}, .box_h = {h}, "
                   f".ofs_x = {xo}, .ofs_y = {yo}}}")
        idx += len(data)
        cps.append(cp)
    if not cps:
        raise SystemExit(f"{name}: the source has none of the codepoints its range asks for")
    lists, maps = [], []
    for start, end, sparse in character_map_runs(cps):
        first, list_name = cps[start], "NULL"
        if sparse:
            list_name = f"unicode_list_{len(maps)}"   # named by its cmap's index, as lv_font_conv does
            offsets = ", ".join(f"0x{point - first:x}" for point in cps[start:end])
            lists.append(f"static const uint16_t {list_name}[] = {{\n    {offsets}\n}};\n\n")
        maps.append(f"""    {{
        .range_start = {first}, .range_length = {cps[end - 1] - first + 1}, .glyph_id_start = {start + 1},
        .unicode_list = {list_name}, .glyph_id_ofs_list = NULL, .list_length = {end - start if sparse else 0},
        .type = LV_FONT_FMT_TXT_CMAP_{"SPARSE_TINY" if sparse else "FORMAT0_TINY"}
    }}""")
    return f"""/*******************************************************************************
 * Size: {line_height} px
 * Bpp: 1
 * Opts: {opts}
 * Font: {notice}
 ******************************************************************************/

#include "lvgl.h"

static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {{
{"".join(bits)}}};

static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {{
    {{.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0}} /* id = 0 reserved */,
{(","+chr(10)).join(dsc)}
}};

{"".join(lists)}static const lv_font_fmt_txt_cmap_t cmaps[] = {{
{(","+chr(10)).join(maps)}
}};

static const lv_font_fmt_txt_dsc_t font_dsc = {{
    .glyph_bitmap = glyph_bitmap,
    .glyph_dsc = glyph_dsc,
    .cmaps = cmaps,
    .kern_dsc = NULL,
    .kern_scale = 0,
    .cmap_num = {len(maps)},
    .bpp = 1,
    .kern_classes = 0,
    .bitmap_format = 0,
}};

const lv_font_t {name} = {{
    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,
    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,
    .line_height = {line_height},
    .base_line = {base_line},
    .subpx = LV_FONT_SUBPX_NONE,
    .underline_position = -1,
    .underline_thickness = 1,
    .dsc = &font_dsc,
    .fallback = NULL,
    .user_data = NULL,
}};
"""


def make(name, src, ranges, notice):
    pin, file = src
    table, ascent, descent = read_bdf(dep(pin) / file)
    if notice == "terminus-df":
        cell = SHARP_S[Path(file).name]
        table[0x1E9E] = (len(cell[0]), len(cell[0]), len(cell), 0, 0, [int(r.replace(".", "0").replace("#", "1"), 2) for r in cell])
    want = sorted(codepoints(ranges))
    have = [(cp, (table[cp][0],) + crop(*table[cp][1:])) for cp in want if cp in table]
    opts = f"tools/monofonts.py {pin}:{file} -r {ranges} --format lvgl (bdf, 1 bpp, unscaled)"
    (THEME / f"{name}.c").write_text(fontshare.pool(emit(name, opts, NOTICE[notice], ascent + descent, descent, have)))
    return want


# ---- --report ------------------------------------------------------------

def parse_c(text):
    """{codepoint: (w, h, rows)} back out of a generated 1 bpp table."""
    data = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", text.split("glyph_bitmap[] = {", 1)[1].split("};")[0])]
    dsc = [tuple(int(v) for v in m) for m in re.findall(
        r"\.bitmap_index = (\d+), \.adv_w = \d+, \.box_w = (\d+), \.box_h = (\d+)", text)][1:]
    cps = []
    for m in re.finditer(r"\.range_start = (\d+), \.range_length = (\d+), \.glyph_id_start = \d+,\s*"
                         r"\.unicode_list = (\w+), \.glyph_id_ofs_list = \w+, \.list_length = (\d+)", text):
        start, span, lst = int(m.group(1)), int(m.group(2)), m.group(3)
        if lst == "NULL":
            cps += range(start, start + span)
        else:
            body = text.split(f"{lst}[] = {{", 1)[1].split("};")[0]
            cps += [start + int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", body)]
    out = {}
    for cp, (bi, w, h) in zip(cps, dsc):
        bitstr = "".join(f"{b:08b}" for b in data[bi:bi + (w * h + 7) // 8])
        out[cp] = (w, h, [bitstr[y * w:(y + 1) * w] for y in range(h)])
    return out


def stem(g, ch):
    """The ink runs across the row a quarter down the glyph: above H's bar, through l's stem."""
    if ord(ch) not in g:
        return "-"
    w, h, rows = g[ord(ch)]
    runs = re.findall(r"1+", rows[h // 4]) if h else []
    return ",".join(str(len(r)) for r in runs) or "0"


def report(name, want):
    g = parse_c((THEME / f"{name}.c").read_text())
    miss = [cp for cp in want if cp not in g]
    ger = "".join(c for c in GERMAN if ord(c) not in g)
    print(f"{name:20s} glyphs {len(g):3d}  missing {len(miss):2d} "
          f"{' '.join(f'U+{c:04X}' for c in miss[:8])}{' ...' if len(miss) > 8 else ''}"
          f"  german-missing '{ger}'  stem l={stem(g, 'l')} H={stem(g, 'H')}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--only")
    ap.add_argument("--report", action="store_true")
    a = ap.parse_args()
    for n in (n for n in FACES if not a.only or n == a.only):
        want = make(n, *FACES[n])
        print(f"{n}.c: {(THEME / f'{n}.c').stat().st_size} B of source")
        if a.report:
            report(n, want)
    return 0


if __name__ == "__main__":
    sys.exit(main())
