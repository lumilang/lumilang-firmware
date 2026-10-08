/* @req HW-39
 * The screen proof drawn into a framebuffer per display class (an RGB LCD, an SPI LCD, an i80
 * LCD, a round panel, 1-bit e-paper) from bfp_qr.c's rectangles - the ones panel_proof.c hands
 * to LVGL - then held to §5.6: two values only, whole-pixel modules of >= 2 px, the 4-module
 * quiet zone, the inscribed square on a round panel, the footer under the code, and decoded back
 * with quirc. A panel too small for 2 px modules gets text, never a code.
 * Built and run by probe/test/test_fingerprint.py.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bfp_qr.h"
#include "quirc.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

#define WHITE 255
#define BLACK 0

typedef struct {
    uint8_t *px;
    int w, h;
} fb_t;

static void paint(void *ctx, int x, int y, int w, int h)
{
    fb_t *fb = ctx;
    for (int j = y; j < y + h; j++) {
        for (int i = x; i < x + w; i++) {
            if (i < 0 || j < 0 || i >= fb->w || j >= fb->h) {
                fails++;
                printf("  FAIL  a rectangle leaves the panel at %d,%d\n", i, j);
                return;
            }
            fb->px[j * fb->w + i] = BLACK;
        }
    }
}

typedef struct {
    const char *name;
    int w, h;
    bool round, colour;
} panel_t;

/* What panel_proof.c's build() decides, with the theme's line heights. */
static void layout(const panel_t *p, int modules, bfp_qr_layout_t *l, int *footer_h)
{
    static const int DIGITS[] = {63, 46, 26};   /* lumilang_display_62, numeral_44, title_22 */
    int region = p->round ? (p->w < p->h ? p->w : p->h) * 7071 / 10000 : p->h;
    int digits = DIGITS[bfp_qr_pick_font(region, DIGITS, 3)];
    *footer_h = bfp_qr_footer_h(digits, 15);   /* lumilang_caption_12 */
    bfp_qr_screen_t s = {.w = p->w, .h = p->h, .round = p->round, .footer_h = *footer_h};
    bfp_qr_layout(&s, modules, l);
}

static bool decodes(const fb_t *fb, const char *want)
{
    struct quirc *q = quirc_new();
    bool ok = false;
    if (q && quirc_resize(q, fb->w, fb->h) == 0) {
        uint8_t *img = quirc_begin(q, NULL, NULL);
        memcpy(img, fb->px, (size_t) fb->w * fb->h);
        quirc_end(q);
        for (int i = 0; i < quirc_count(q) && !ok; i++) {
            struct quirc_code code;
            struct quirc_data data;
            quirc_extract(q, i, &code);
            ok = quirc_decode(&code, &data) == QUIRC_SUCCESS && !strcmp((char *) data.payload, want);
        }
    }
    quirc_destroy(q);
    return ok;
}

static void one(const panel_t *p, const char *url)
{
    uint8_t qr[BFP_QR_BYTES];
    int modules = bfp_qr_encode(url, qr);
    CHECK(modules > 0, "%s: the url encodes", p->name);
    bfp_qr_layout_t l;
    int footer_h;
    layout(p, modules, &l, &footer_h);
    fb_t fb = {calloc((size_t) p->w * p->h, 1), p->w, p->h};
    memset(fb.px, WHITE, (size_t) p->w * p->h);
    bfp_qr_rects(qr, &l, paint, &fb);
    if (!l.code) {
        printf("  %-16s %3dx%-3d no code (module would be < 2 px): text\n", p->name, p->w, p->h);
        free(fb.px);
        return;
    }
    /* The arrow, as the footer draws it, and the colour squares as values a code never uses. */
    int ah = 26 * 2 / 3;
    bfp_arrow_rects(l.ax + l.aw / 2, l.footer_y + BFP_QR_PAD, ah, paint, &fb);
    int bad = 0, offgrid = 0;
    for (int y = l.y; y < l.y + l.side; y++) {
        for (int x = l.x; x < l.x + l.side; x++) {
            uint8_t v = fb.px[y * p->w + x];
            bad += v != BLACK && v != WHITE;
            int mx = (x - l.x) / l.scale - BFP_QR_QUIET, my = (y - l.y) / l.scale - BFP_QR_QUIET;
            bool dark = mx >= 0 && my >= 0 && mx < modules && my < modules && bfp_qr_module(qr, mx, my);
            offgrid += (v == BLACK) != dark;
        }
    }
    CHECK(!bad, "%s: %d pixels neither black nor white", p->name, bad);
    CHECK(!offgrid, "%s: %d pixels off the whole-pixel module grid (or in the quiet zone)", p->name, offgrid);
    CHECK(l.scale >= BFP_QR_MIN_PX && l.side == (modules + 2 * BFP_QR_QUIET) * l.scale,
          "%s: module %d px, side %d", p->name, l.scale, l.side);
    CHECK(l.footer_y >= l.y + l.side && l.footer_y + footer_h <= l.ay + l.ah,
          "%s: the footer is under the code and inside the drawable area", p->name);
    if (p->round) {
        double r = p->w / 2.0, cx = p->w / 2.0, cy = p->h / 2.0;
        int corner[4][2] = {{l.ax, l.ay}, {l.ax + l.aw, l.ay}, {l.ax, l.ay + l.ah}, {l.ax + l.aw, l.ay + l.ah}};
        for (int i = 0; i < 4; i++) {
            CHECK(hypot(corner[i][0] - cx, corner[i][1] - cy) <= r + 0.5,
                  "%s: the drawable square's corner %d is on the glass", p->name, i);
        }
    }
    CHECK(decodes(&fb, url), "%s: quirc reads the url back", p->name);
    printf("  %-16s %3dx%-3d v%d %2d modules x %d px, code %3d px at %3d,%-3d footer %d px%s\n",
           p->name, p->w, p->h, (modules - 17) / 4, modules, l.scale, l.side, l.x, l.y, footer_h,
           p->colour ? ", colour squares" : "");
    free(fb.px);
}

static void test_parse(void)
{
    bfp_proof_t p;
    CHECK(!bfp_proof_parse_line("HTTPS://API.EXAMPLE/S/ABC 42 RGB", &p) && !strcmp(p.colours, "rgb")
          && !strcmp(p.digits, "42"), "an identified board's proof");
    CHECK(!bfp_proof_parse_line("- 07", &p) && !p.url[0] && !p.colours[0], "the pick path: digits only");
    CHECK(bfp_proof_parse_line("http://x/S/A 42", &p), "plain http is refused");
    CHECK(bfp_proof_parse_line("- 4", &p) && bfp_proof_parse_line("- 4a", &p) && bfp_proof_parse_line("- 123", &p),
          "two digits exactly");
    CHECK(bfp_proof_parse_line("- 42 rrg", &p) && bfp_proof_parse_line("- 42 rgbx", &p), "colours r, g, b once each");
    CHECK(bfp_proof_parse_line("- 42 gbr extra", &p) && bfp_proof_parse_line("", &p), "nothing more, nothing less");
    char longurl[BFP_PROOF_URL_MAX + 40] = "https://";
    memset(longurl + 8, 'A', sizeof(longurl) - 9);
    longurl[sizeof(longurl) - 1] = '\0';
    CHECK(bfp_proof_parse_line(longurl, &p) != NULL, "an over-long url is refused");
}

int main(void)
{
    /* 26 characters of Crockford base32, upper case, so the code is alphanumeric (§5.6). */
    const char *url = "HTTPS://API.DISPLAY-FLEET.EXAMPLE.ORG/S/0123456789ABCDEFGHJKMNPQRS";
    static const panel_t PANELS[] = {
        {"rgb 4848S040", 480, 480, false, true},
        {"i80 dlc35010r", 480, 320, false, true},
        {"spi 2.4in", 320, 240, false, true},
        {"round 2424S012", 240, 240, true, true},
        {"epd nm-epd-420", 400, 300, false, false},
        {"epd trmnl", 800, 480, false, false},
        {"tiny 64x64", 64, 64, false, true},
    };
    test_parse();
    for (size_t i = 0; i < sizeof(PANELS) / sizeof(PANELS[0]); i++) {
        one(&PANELS[i], url);
    }
    /* The tiny panel takes the text path; the round one still has a code at 2 px or more. */
    bfp_qr_layout_t l;
    int fh;
    uint8_t qr[BFP_QR_BYTES];
    int m = bfp_qr_encode(url, qr);
    layout(&PANELS[6], m, &l, &fh);
    CHECK(!l.code && l.scale == 0, "a module under 2 px draws no code");
    layout(&PANELS[3], m, &l, &fh);
    CHECK(l.code && l.scale >= 2, "the round 1.28\" panel carries the code");
    printf("test_lumip_qr: %s\n", fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
