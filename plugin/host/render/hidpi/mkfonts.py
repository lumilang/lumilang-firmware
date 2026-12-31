#!/usr/bin/env python3
"""The 2x faces a density-2 render draws with (host and wasm builds only).

    mkfonts.py --conv DIR/lv_font_conv.js --ttf DIR [--only NAME]

Each lumilang/engine/theme face again at twice its size, from its own Opts line.
Only the glyph pictures are used: lumilang_fonts.c takes every advance and the
line height from the 1x face, doubled, so text at d=2 measures exactly twice
its 1x width - which is also why kerning is left out here.

--ttf holds what the Opts lines name, and it must be the source the 1x faces
were made from - a newer Young Serif draws other digits (test_parity.py found
it). Before writing a 2x face this regenerates the 1x one and refuses unless
its glyph pictures and metrics match the committed file (whose pictures sit in a pool, tools/fontshare.py). The sources that do:
  static/Figtree-{400,500,600}.ttf  google/fonts ofl/figtree/Figtree[wght].ttf,
                                    instanced at wght 400/500/600 (fontTools)
  static/YoungSerif-400.ttf         google/fonts ofl/youngserif, Version 3.003
  node_modules/@phosphor-icons/web  2.1.2
each Figtree/Young Serif with its tnum digits frozen into the cmap (lumilang_fonts.h).
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3] / "tools"))
import fontshare  # noqa: E402

THEME = HERE.parents[3] / "lumilang" / "engine" / "theme"
FACES = ("hearth_body_17", "hearth_caption_12", "hearth_label_14", "hearth_title_22",
         "hearth_numeral_44", "hearth_display_62", "icons_regular_24", "icons_fill_24")


def glyphs(text):
    """Each glyph's picture and the per-glyph metrics, whatever the arrays are named and wherever the pictures sit."""
    return fontshare.pictures(text), re.sub(r"\.bitmap_index = \d+, ", "", "".join(
        re.findall(r"\{\.bitmap_index.*?\}", text)))


def make(face, conv, ttf):
    committed = (THEME / f"{face}.c").read_text()
    o = re.search(r"\* Opts: (.*)", committed).group(1).split()
    font = o.index("--font") + 1
    o[font] = str(ttf / o[font])
    out = HERE.parents[3] / "lumilang-engine" / "web" / "driver" / "hidpi" / "fonts" / f"{face}_2x.c"
    subprocess.run(["node", str(conv)] + o[:o.index("-o")] + ["-o", str(out)], check=True)
    if glyphs(out.read_text()) != glyphs(committed):
        out.unlink()
        raise SystemExit(f"{face}: {o[font]} does not reproduce theme/{face}.c - not the source it was made from")
    o[o.index("--size") + 1] = str(2 * int(o[o.index("--size") + 1]))
    subprocess.run(["node", str(conv)] + o[:o.index("-o")] + ["--no-kerning", "-o", str(out)], check=True)
    out.write_text(out.read_text().replace(str(ttf) + "/", "").replace(str(out), out.name))
    print(f"{out.name}: {out.stat().st_size} B of source")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--conv", required=True, type=Path)
    ap.add_argument("--ttf", required=True, type=Path)
    ap.add_argument("--only")
    a = ap.parse_args()
    for face in FACES:
        if not a.only or a.only == face:
            make(face, a.conv, a.ttf)
    return 0


if __name__ == "__main__":
    sys.exit(main())
