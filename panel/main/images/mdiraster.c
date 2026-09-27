/*
 * mdiraster - glyphs of a TrueType font as A8 squares, for mdigen.py (UI-63).
 *
 *     mdiraster <font.ttf> <px> <codepoint hex>...
 *
 * Writes px*px bytes per codepoint to stdout, the em square scaled to px.
 * A host tool, never firmware: LVGL's own stb_truetype rasterises, because
 * the CI image carries neither Pillow nor node. Exit 0 wrote, 2 could not.
 * @req UI-63
 */
#define STB_TRUETYPE_IMPLEMENTATION
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stb_truetype_htcw.h"

static unsigned char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    unsigned char *buf = NULL;
    long n = -1;
    if (f && !fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 && !fseek(f, 0, SEEK_SET) &&
        (buf = malloc((size_t) n)) && fread(buf, 1, (size_t) n, f) != (size_t) n) {
        free(buf);
        buf = NULL;
    }
    if (f) fclose(f);
    return buf;
}

/* One glyph into `sq`, its em square px wide; `tmp` holds 4 * px * px. */
static void glyph(const stbtt_fontinfo *f, int cp, int px, float scale, int base,
                  unsigned char *sq, unsigned char *tmp)
{
    int x0, y0, x1, y1;
    memset(sq, 0, (size_t) px * px);
    stbtt_GetCodepointBitmapBox(f, cp, scale, scale, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || w > 2 * px || h > 2 * px) return;
    stbtt_MakeCodepointBitmap(f, tmp, w, h, w, scale, scale, cp);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int X = x0 + x, Y = base + y0 + y;
            if (X >= 0 && X < px && Y >= 0 && Y < px) sq[Y * px + X] = tmp[y * w + x];
        }
    }
}

int main(int argc, char **argv)
{
    int px = argc > 2 ? atoi(argv[2]) : 0;
    if (argc < 4 || px <= 0 || px > 256) {
        fprintf(stderr, "usage: mdiraster <font.ttf> <px 1..256> <codepoint hex>...\n");
        return 2;
    }
    unsigned char *ttf = slurp(argv[1]);
    stbtt_fontinfo f;
    if (!ttf || !stbtt_InitFont(&f, ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) {
        fprintf(stderr, "mdiraster: %s is not a font it can read\n", argv[1]);
        free(ttf);
        return 2;
    }
    float scale = stbtt_ScaleForMappingEmToPixels(&f, (float) px);
    int ascent;
    stbtt_GetFontVMetrics(&f, &ascent, NULL, NULL);
    unsigned char *sq = malloc((size_t) px * px), *tmp = malloc((size_t) 4 * px * px);
    int rc = sq && tmp ? 0 : 2;
    for (int i = 3; i < argc && !rc; i++) {
        glyph(&f, (int) strtol(argv[i], NULL, 16), px, scale, (int) (ascent * scale + 0.5f), sq, tmp);
        if (fwrite(sq, 1, (size_t) px * px, stdout) != (size_t) px * px) rc = 2;
    }
    free(sq);
    free(tmp);
    free(ttf);
    return rc;
}
