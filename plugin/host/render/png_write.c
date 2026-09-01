/* @req PLG-21
 *
 * A PNG writer with no dependencies.
 *
 * The lab has no zlib and no libpng, and adding either to get a screenshot
 * out of a development harness is a package on every machine that ever wants
 * to run it. Deflate has a stored mode - blocks that are literally the bytes,
 * with a length and its complement - and it is legal deflate, so what comes
 * out is a real PNG that any viewer opens. It is roughly the size of the raw
 * pixels: a 480x320 screenshot lands near 460 KB rather than the 20 KB a
 * compressor would manage.
 *
 * That trade is the right way round here. These files are read by a person
 * looking at a layout, or diffed by a test, seconds after they are written,
 * and then deleted. Paying a dependency to make them smaller would cost the
 * property that matters most about this harness, which is that it runs
 * anywhere with a C compiler.
 */
#include "png_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t crc_table[256];
static int crc_ready;

static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) {
            c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
        }
        crc_table[n] = c;
    }
    crc_ready = 1;
}

static uint32_t crc32_of(const uint8_t *buf, size_t len, uint32_t c)
{
    if (!crc_ready) crc_init();
    for (size_t i = 0; i < len; i++) {
        c = crc_table[(c ^ buf[i]) & 0xff] ^ (c >> 8);
    }
    return c;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t) (v >> 24); p[1] = (uint8_t) (v >> 16);
    p[2] = (uint8_t) (v >> 8);  p[3] = (uint8_t) v;
}

static bool chunk(FILE *f, const char *type, const uint8_t *data, size_t len)
{
    uint8_t hdr[4];
    be32(hdr, (uint32_t) len);
    if (fwrite(hdr, 1, 4, f) != 4) return false;
    if (fwrite(type, 1, 4, f) != 4) return false;
    if (len && fwrite(data, 1, len, f) != len) return false;
    uint32_t c = crc32_of((const uint8_t *) type, 4, 0xffffffffu);
    c = crc32_of(data, len, c) ^ 0xffffffffu;
    uint8_t crc[4];
    be32(crc, c);
    return fwrite(crc, 1, 4, f) == 4;
}

bool png_write_rgb(const char *path, const uint8_t *rgb, int w, int h)
{
    if (w <= 0 || h <= 0) return false;

    /* The raw stream a PNG deflates: every row prefixed with a filter byte,
     * 0 meaning "no filter". */
    size_t stride = (size_t) w * 3;
    size_t raw_len = (stride + 1) * (size_t) h;
    uint8_t *raw = malloc(raw_len);
    if (!raw) return false;
    for (int y = 0; y < h; y++) {
        raw[(stride + 1) * (size_t) y] = 0;
        memcpy(raw + (stride + 1) * (size_t) y + 1, rgb + stride * (size_t) y, stride);
    }

    /* zlib stream: 0x78 0x01, then stored deflate blocks, then adler32. */
    size_t blocks = (raw_len + 65534) / 65535;
    size_t z_len = 2 + blocks * 5 + raw_len + 4;
    uint8_t *z = malloc(z_len);
    if (!z) { free(raw); return false; }
    size_t zi = 0;
    z[zi++] = 0x78;
    z[zi++] = 0x01;
    size_t at = 0;
    while (at < raw_len) {
        size_t n = raw_len - at;
        if (n > 65535) n = 65535;
        z[zi++] = (at + n >= raw_len) ? 1 : 0;      /* BFINAL, BTYPE=stored */
        z[zi++] = (uint8_t) (n & 0xff);
        z[zi++] = (uint8_t) (n >> 8);
        z[zi++] = (uint8_t) (~n & 0xff);
        z[zi++] = (uint8_t) ((~n >> 8) & 0xff);
        memcpy(z + zi, raw + at, n);
        zi += n;
        at += n;
    }
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_len; i++) {
        a = (a + raw[i]) % 65521;
        b = (b + a) % 65521;
    }
    be32(z + zi, (b << 16) | a);
    zi += 4;
    free(raw);

    FILE *f = fopen(path, "wb");
    if (!f) { free(z); return false; }
    static const uint8_t sig[8] = {137, 'P', 'N', 'G', '\r', '\n', 26, '\n'};
    bool ok = fwrite(sig, 1, 8, f) == 8;

    uint8_t ihdr[13];
    be32(ihdr, (uint32_t) w);
    be32(ihdr + 4, (uint32_t) h);
    ihdr[8] = 8;                                   /* bit depth */
    ihdr[9] = 2;                                   /* colour type: truecolour */
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    ok = ok && chunk(f, "IHDR", ihdr, sizeof(ihdr));
    ok = ok && chunk(f, "IDAT", z, zi);
    ok = ok && chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(z);
    return ok;
}
