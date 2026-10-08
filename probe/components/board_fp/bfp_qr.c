/* @req HW-39
 * The proof's code and layout: nayuki's qrcodegen (MIT, deps/qrcodegen.json) at ECC M, modules a
 * whole number of pixels >= 2 with a 4-module quiet zone, in the inscribed square on a round
 * panel, and pure rectangles so nothing between here and the glass can grey an edge. */
#include "bfp_qr.h"

#include <string.h>

#include "qrcodegen.h"

_Static_assert(BFP_QR_BYTES == qrcodegen_BUFFER_LEN_FOR_VERSION(BFP_QR_VMAX), "BFP_QR_BYTES");

int bfp_qr_encode(const char *text, uint8_t qr[BFP_QR_BYTES])
{
    uint8_t tmp[BFP_QR_BYTES];
    if (strlen(text) >= BFP_QR_BYTES
        || !qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                                 BFP_QR_VMAX, qrcodegen_Mask_AUTO, false)) {
        return 0;
    }
    return qrcodegen_getSize(qr);
}

bool bfp_qr_module(const uint8_t *qr, int x, int y)
{
    return qrcodegen_getModule(qr, x, y);
}

static int isqrt(int v)
{
    int r = 0;
    while ((r + 1) * (r + 1) <= v) {
        r++;
    }
    return r;
}

void bfp_qr_layout(const bfp_qr_screen_t *s, int modules, bfp_qr_layout_t *l)
{
    memset(l, 0, sizeof(*l));
    l->aw = s->w;
    l->ah = s->h;
    if (s->round) {
        int d = s->w < s->h ? s->w : s->h;
        l->aw = l->ah = isqrt(d * d / 2);
        l->ax = (s->w - l->aw) / 2;
        l->ay = (s->h - l->ah) / 2;
    }
    int room_h = l->ah - s->footer_h;
    int room = room_h < l->aw ? room_h : l->aw;
    l->modules = modules;
    l->scale = modules > 0 && room > 0 ? room / (modules + 2 * BFP_QR_QUIET) : 0;
    l->code = l->scale >= BFP_QR_MIN_PX;
    if (!l->code) {
        l->scale = 0;
        l->footer_y = l->ay + l->ah / 2;
        return;
    }
    l->side = (modules + 2 * BFP_QR_QUIET) * l->scale;
    l->x = l->ax + (l->aw - l->side) / 2;
    l->y = l->ay + (room_h - l->side) / 2;
    l->footer_y = l->y + l->side;
}

int bfp_qr_footer_h(int digits_line_h, int caption_line_h)
{
    return digits_line_h + caption_line_h + 3 * BFP_QR_PAD;
}

int bfp_qr_pick_font(int region_h, const int *line_h, int n)
{
    for (int i = 0; i < n; i++) {
        if (line_h[i] * 5 <= region_h) {
            return i;
        }
    }
    return n - 1;
}

void bfp_qr_rects(const uint8_t *qr, const bfp_qr_layout_t *l, bfp_rect_fn fn, void *ctx)
{
    if (!l->code) {
        return;
    }
    int x0 = l->x + BFP_QR_QUIET * l->scale, y0 = l->y + BFP_QR_QUIET * l->scale;
    for (int y = 0; y < l->modules; y++) {
        for (int x = 0; x < l->modules;) {
            if (!qrcodegen_getModule(qr, x, y)) {
                x++;
                continue;
            }
            int run = 1;
            while (x + run < l->modules && qrcodegen_getModule(qr, x + run, y)) {
                run++;
            }
            fn(ctx, x0 + x * l->scale, y0 + y * l->scale, run * l->scale, l->scale);
            x += run;
        }
    }
}

void bfp_arrow_rects(int cx, int top, int h, bfp_rect_fn fn, void *ctx)
{
    /* A row per pixel: half-width grows one pixel every row, so the shape is the same on any
     * panel and its edges are on the grid. The bottom third is the shaft. */
    int head = h * 2 / 3, shaft = h - head, sw = h / 6 > 1 ? h / 6 : 1;
    for (int r = 0; r < head; r++) {
        fn(ctx, cx - r, top + r, 2 * r + 1, 1);
    }
    fn(ctx, cx - sw, top + head, 2 * sw + 1, shaft);
}
