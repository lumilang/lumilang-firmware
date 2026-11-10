/* @req HW-39
 * The setup's screen proof (probe/FINGERPRINT.md §5.6) as the panel's own document over everything on the glass
 * (lumilang_overlay_load): the code as one 1-bit picture a whole number of pixels a module (bfp_qr.c's modules, the ones
 * the host test decodes), the two check digits in the largest face that fits, a this-way-up arrow drawn the same way,
 * and on a colour panel three squares in the service's order. E-paper goes white in one full refresh, then takes the
 * code in another. It stays until a touch or 10 minutes. */
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "bfp_qr.h"
#include "lumilang.h"
#include "lumilang_fonts.h"
#include "panel.h"
#include "plug.h"
#include "plug_doc.h"
#include "proof_read.h"

#define PROOF_SHOW_US (10LL * 60 * 1000 * 1000)
#define PROOF_VERB "sys.proof.dismiss"   /* the sheet's tap; local, so main.c acts on it */
#define INK "\"color\":\"#000000\""        /* black on white whatever the theme: a picture a phone decodes */

static const char *TAG = "proof";
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bfp_proof_t s_want;
static volatile bool s_wanted;

static bool s_shown;             /* the overlay is up */
static uint8_t *s_qr;            /* the code, BFP_QR_BYTES */
static bfp_qr_layout_t s_lay;
static int64_t s_since;
static int s_stage;              /* e-paper: 1 white is out, 2 the code */
static bfp_proof_t *s_now;       /* what is shown; heap, only while it is */

bool panel_proof_request(const bfp_proof_t *p)
{
    portENTER_CRITICAL(&s_lock);
    s_want = *p;
    s_wanted = true;
    portEXIT_CRITICAL(&s_lock);
    return lv_display_get_default() != NULL;
}

bool ctrl_proof(const char *json)
{
    bfp_proof_t proof;
    const char *why = proof_read(json, &proof);
    if (why) {
        ESP_LOGW(TAG, "dn/setup/proof refused: %s", why);
        return false;
    }
    return panel_proof_request(&proof);
}

/* ---- the pictures: one bit a pixel, index 1 black ---------------------------------------------------------------- */

static const uint8_t INK_PALETTE[8] = {0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0xff};   /* 0 white, 1 black (B G R A) */

typedef struct { uint8_t *bits; int width, height, stride; } bitmap_t;

/* A pixel outside the picture is left out, as the glass clipped the arrow's wide rows. */
static void bitmap_set(bitmap_t *map, int x, int y)
{
    if (x >= 0 && y >= 0 && x < map->width && y < map->height) map->bits[y * map->stride + x / 8] |= (uint8_t) (0x80 >> (x % 8));
}

static void bitmap_rect(void *context, int x, int y, int w, int h)
{
    for (int row = y; row < y + h; row++)
        for (int column = x; column < x + w; column++) bitmap_set(context, column, row);
}

/* A `src` value for a `w` x `h` one-bit picture whose black pixels `paint` sets; heap, NULL without room. */
static char *picture_source(int w, int h, void (*paint)(bitmap_t *))
{
    bitmap_t map = {.width = w, .height = h, .stride = (w + 7) / 8};
    size_t bytes = sizeof INK_PALETTE + (size_t) map.stride * h;
    uint8_t *data = calloc(1, bytes);
    size_t cap = (bytes + 12 + 2) / 3 * 4 + 24;
    char *source = data ? malloc(cap) : NULL;
    if (source) {
        memcpy(data, INK_PALETTE, sizeof INK_PALETTE);
        map.bits = data + sizeof INK_PALETTE;
        paint(&map);
        memcpy(source, "{\"data\":\"", 9);
        size_t at = 9 + lumilang_inline_indexed(1, w, h, data, bytes, source + 9, cap - 9);
        memcpy(source + at, "\"}", 3);
    }
    free(data);
    return source;
}

static void paint_code(bitmap_t *map)
{
    for (int y = 0; y < s_lay.modules; y++)
        for (int x = 0; x < s_lay.modules; x++)
            if (bfp_qr_module(s_qr, x, y)) bitmap_set(map, x + BFP_QR_QUIET, y + BFP_QR_QUIET);
}

static void paint_arrow(bitmap_t *map)
{
    bfp_arrow_rects((map->width - 1) / 2, 0, map->width, bitmap_rect, map);   /* the centre of the box, as the glass took it */
}

/* ---- the document ------------------------------------------------------------------------------------------------ */

static int s_width, s_height;   /* the glass, for `at` */

/* `at`: the centre of a `w` x `h` box whose corner is (x, y), as a share of the glass to two places. */
static bool at(plug_doc_writer_t *w, int x, int y, int box_w, int box_h)
{
    int px = (2 * x + box_w) * 5000 / s_width, py = (2 * y + box_h) * 5000 / s_height;
    return plug_doc_writef(w, "\"at\":[%d.%02d,%d.%02d],", px / 100, px % 100, py / 100, py % 100);
}

static void square(plug_doc_writer_t *w, int side, char colour)
{
    plug_doc_writef(w, ",{\"type\":\"box\",\"width\":%d,\"height\":%d,\"style\":{\"background-color\":\"#%s\"}}", side, side,
                    colour == 'r' ? "ff0000" : colour == 'g' ? "00ff00" : "0000ff");
}

/* The digits, the arrow and the squares in one row; "this way up" under it. `more`: a child was written before. */
static void footer(plug_doc_writer_t *w, const lv_font_t *digits, int y, bool more)
{
    int line = digits->line_height, arrow = line * 2 / 3;
    plug_doc_writef(w, "%s{\"type\":\"row\",\"id\":\"proof_row\",\"width\":%d,\"height\":%d,\"justify\":\"center\",\"align\":\"center\","
                    "\"gap\":%d,", more ? "," : "", s_lay.aw, line + BFP_QR_PAD, line / 3);
    at(w, s_lay.ax, y, s_lay.aw, line + BFP_QR_PAD);
    plug_doc_writef(w, "\"children\":[{\"type\":\"label\",\"id\":\"proof_digits\",\"text\":\"%s\",\"class\":\"d\"},"
                    "{\"type\":\"image\",\"id\":\"proof_arrow\",\"alt\":\"this way up\",\"fit\":\"none\",\"width\":%d,\"height\":%d,\"src\":",
                    s_now->digits, arrow, arrow);
    char *source = picture_source(arrow, arrow, paint_arrow);
    plug_doc_writef(w, "%s}", source ? source : "\"arrow-up\"");
    free(source);
    if (s_now->colours[0] && !panel_display_is_epd())
        for (int i = 0; i < 3; i++) square(w, arrow, s_now->colours[i]);
    plug_doc_writef(w, "]},{\"type\":\"label\",\"text\":\"this way up\",\"class\":\"c\",\"width\":%d,\"text-align\":\"center\",", s_lay.aw);
    at(w, s_lay.ax, y + line + 2 * BFP_QR_PAD, s_lay.aw, lumilang_caption_12.line_height);
    plug_doc_writef(w, "\"id\":\"proof_up\"}");
}

static const char *const ROLE[] = {"display", "numeral", "title"};

/* The sheet: white, and the code with its footer unless `plain` (e-paper's first refresh). */
static bool write_document(plug_doc_writer_t *w, bool plain)
{
    bool round = !strcmp(lumilang_screen().shape, "round");
    const lv_font_t *fonts[] = {&lumilang_display_62, &lumilang_numeral_44, &lumilang_title_22};
    int heights[] = {fonts[0]->line_height, fonts[1]->line_height, fonts[2]->line_height};
    int region = round ? (s_width < s_height ? s_width : s_height) * 7071 / 10000 : s_height;
    int pick = bfp_qr_pick_font(region, heights, 3);
    const lv_font_t *digits = fonts[pick];
    bfp_qr_screen_t screen = {.w = s_width, .h = s_height, .round = round,
                              .footer_h = bfp_qr_footer_h(digits->line_height, lumilang_caption_12.line_height)};
    int modules = 0;
    if (!plain && s_now->url[0]) {
        s_qr = s_qr ? s_qr : malloc(BFP_QR_BYTES);
        modules = s_qr ? bfp_qr_encode(s_now->url, s_qr) : 0;
        if (!modules) ESP_LOGW(TAG, "the url did not encode - showing it as text");
    }
    bfp_qr_layout(&screen, modules, &s_lay);
    plug_doc_writef(w, "{\"lumilang\":1,\"id\":\"proof\",\"classes\":{\"d\":{\"font\":\"%s\"," INK "},\"c\":{\"font\":\"caption\"," INK "},"
                    "\"u\":{\"font\":\"body\"," INK "}},\"root\":{\"type\":\"box\",\"id\":\"proof_sheet\",\"width\":\"100%%\","
                    "\"height\":\"100%%\",\"style\":{\"background-color\":\"#ffffff\"},\"on\":{\"tap\":{\"emit\":\"" PROOF_VERB "\"}},"
                    "\"children\":[", ROLE[pick]);
    if (plain) return plug_doc_writef(w, "]}}");
    int y = s_lay.footer_y, side = s_lay.modules + 2 * BFP_QR_QUIET;
    bool more = s_now->url[0];
    if (s_lay.code) {
        char *source = picture_source(side, side, paint_code);
        plug_doc_writef(w, "{\"type\":\"image\",\"id\":\"proof_code\",\"alt\":\"setup code\",\"fit\":\"fill\",\"width\":%d,\"height\":%d,",
                        s_lay.side, s_lay.side);
        at(w, s_lay.x, s_lay.y, s_lay.side, s_lay.side);
        plug_doc_writef(w, "\"src\":%s}", source ? source : "\"qrcode\"");
        free(source);
    } else {
        /* No code: the pick-from-the-list path (digits and arrow only), or a module under 2 px (the url as text). */
        if (more) {
            char url[6 * BFP_PROOF_URL_MAX + 1];
            lumilang_json_escape(url, sizeof url, s_now->url);
            plug_doc_writef(w, "{\"type\":\"label\",\"id\":\"proof_url\",\"text\":\"%s\",\"class\":\"u\",\"width\":%d,\"max-lines\":6,"
                            "\"text-overflow\":\"wrap\",\"text-align\":\"center\",", url, s_lay.aw);
            at(w, s_lay.ax, s_lay.ay + BFP_QR_PAD, s_lay.aw, 4 * lumilang_body_17.line_height);
            plug_doc_writef(w, "\"id\":\"proof_url\"}");
        }
        y = s_lay.ay + (s_lay.ah - screen.footer_h) / 2;
    }
    footer(w, digits, y, more);
    return plug_doc_writef(w, "]}}");
}

static void dismiss(void)
{
    if (s_shown) {
        lumilang_overlay_close();
        s_shown = false;
        panel_display_full_next();   /* the screen underneath comes back without ghosting */
    }
    free(s_qr);
    s_qr = NULL;
    s_stage = 0;
    free(s_now);
    s_now = NULL;
}

bool panel_proof_event(const char *verb)
{
    if (!verb || strcmp(verb, PROOF_VERB)) return false;
    dismiss();
    return true;
}

static void build(bool plain)
{
    lumilang_fonts_ready();
    plug_doc_writer_t *w = lumilang_display_size(&s_width, &s_height) ? plug_doc_write_begin() : NULL;
    if (!w) {
        ESP_LOGE(TAG, "no room to write the proof");
        return;
    }
    plug_doc_err_t why;
    bool written = write_document(w, plain);
    plug_doc_t *doc = plug_doc_write_end(w, &why);
    if (!doc || !written) {
        ESP_LOGE(TAG, "the proof was refused (%s) at line %u, column %u", doc ? "unfinished" : why.why, why.line, why.col);
        if (doc) plug_doc_free(doc);
        return;
    }
    uint64_t fingerprint;
    size_t length;
    luminode_doc_t *tree = plug_doc_unwrap(doc, &fingerprint, &length);
    lumilang_report_t report;
    s_shown = lumilang_overlay_load_parsed("proof", tree, fingerprint, length, NULL, &report) == LUMILANG_OK;
    if (!s_shown) ESP_LOGE(TAG, "the proof did not render - leaving what is on the glass");
}

static void show(void)
{
    s_since = esp_timer_get_time();
    panel_display_full_next();
    if (panel_display_is_epd()) {
        s_stage = 1;   /* white first, in its own full refresh */
        build(true);
        lv_refr_now(NULL);
        return;
    }
    build(false);
}

static void service(lv_timer_t *t)
{
    (void) t;
    if (s_wanted) {
        dismiss();
        s_now = malloc(sizeof(*s_now));
        portENTER_CRITICAL(&s_lock);
        if (s_now) {
            *s_now = s_want;
        }
        s_wanted = false;
        portEXIT_CRITICAL(&s_lock);
        if (s_now) {
            show();
        } else {
            ESP_LOGE(TAG, "no memory for the proof");
        }
        return;
    }
    if (!s_shown) {
        return;
    }
    if (s_stage == 1) {
        s_stage = 2;
        build(false);
        panel_display_full_next();
        lv_refr_now(NULL);
        return;
    }
    if (esp_timer_get_time() - s_since > PROOF_SHOW_US) {
        dismiss();
    }
}

void panel_proof_start(void)
{
    lv_timer_create(service, 100, NULL);
}
