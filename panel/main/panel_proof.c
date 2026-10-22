/* @req HW-39
 * The setup's screen proof (probe/FINGERPRINT.md §5.6) on the top layer: pure black modules on
 * white as whole-pixel rectangles (bfp_qr.c's, the same ones the host test decodes), the two
 * check digits in the largest font that fits, a this-way-up arrow, and on a colour panel three
 * squares in the service's order. E-paper goes white in one full refresh, then takes the code in
 * another. It stays until a touch or 10 minutes. */
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "bfp_qr.h"
#include "lumilang.h"
#include "luminode.h"
#include "panel.h"
#include "lumilang_fonts.h"

#define PROOF_SHOW_US (10LL * 60 * 1000 * 1000)

static const char *TAG = "proof";
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bfp_proof_t s_want;
static volatile bool s_wanted;

static lv_obj_t *s_shown;        /* the overlay, NULL when nothing is up */
static uint8_t *s_qr;            /* the code, BFP_QR_BYTES */
static bfp_qr_layout_t s_lay;
static int64_t s_since;
static int s_stage;              /* e-paper: 1 white is out, 2 the code */
static bfp_proof_t *s_now;     /* what is shown; heap, only while it is */

bool panel_proof_request(const bfp_proof_t *p)
{
    portENTER_CRITICAL(&s_lock);
    s_want = *p;
    s_wanted = true;
    portEXIT_CRITICAL(&s_lock);
    return lv_display_get_default() != NULL;
}

/* A member of the root object by name; not luminode_find_name(), whose index is the LVGL task's alone. */
static uint16_t member(const luminode_doc_t *doc, const char *key)
{
    for (uint16_t node = luminode_first(doc, luminode_root(doc)); node; node = luminode_next(doc, node)) {
        unsigned length = 0;
        const char *name = luminode_key_span(doc, node, &length);
        if (name && length == strlen(key) && !memcmp(name, key, length)) {
            return node;
        }
    }
    return 0;
}

/* `size` is the field's longest plus one, so a value that does not fit is too long. */
static const char *string_or_absent(const luminode_doc_t *doc, const char *key, char *out, size_t size)
{
    uint16_t node = member(doc, key);
    out[0] = '\0';
    if (!node) {
        return NULL;
    }
    if (luminode_type(doc, node) != LUMIN_STRING) {
        return "url, digits and colours are strings";
    }
    return luminode_str_copy(doc, node, out, size) < 0 ? "a field is too long" : NULL;
}

/* dn/setup/proof's {"url","digits","colours"}; url and colours may be absent, digits may not. */
static const char *proof_of(const luminode_doc_t *doc, luminode_err_t error, bfp_proof_t *proof)
{
    const char *why = !doc ? luminode_strerror(error)
                    : luminode_type(doc, luminode_root(doc)) != LUMIN_OBJECT ? "not a JSON object"
                    : !member(doc, "digits") ? "digits are missing" : NULL;
    why = why ? why : string_or_absent(doc, "url", proof->url, sizeof(proof->url));
    why = why ? why : string_or_absent(doc, "digits", proof->digits, sizeof(proof->digits));
    why = why ? why : string_or_absent(doc, "colours", proof->colours, sizeof(proof->colours));
    return why ? why : bfp_proof_check(proof);
}

bool ctrl_proof(const char *json)
{
    luminode_err_t error = LUMINODE_OK;
    luminode_doc_t *doc = luminode_parse(json, strlen(json), &error);
    bfp_proof_t p = {0};
    const char *why = proof_of(doc, error, &p);
    luminode_free(doc);
    if (why) {
        ESP_LOGW(TAG, "dn/setup/proof refused: %s", why);
        return false;
    }
    return panel_proof_request(&p);
}

static void rect(void *ctx, int x, int y, int w, int h)
{
    lv_layer_t *layer = ctx;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_black();
    d.bg_opa = LV_OPA_COVER;
    d.radius = 0;
    lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(layer, &d, &a);
}

static void draw_code(lv_event_t *e)
{
    if (s_stage == 1 || !s_qr) {
        return;
    }
    bfp_qr_rects(s_qr, &s_lay, rect, lv_event_get_layer(e));
}

static void draw_arrow(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target_obj(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    bfp_arrow_rects((a.x1 + a.x2) / 2, a.y1, lv_area_get_height(&a), rect, lv_event_get_layer(e));
}

static void dismiss(void)
{
    if (s_shown) {
        lv_obj_delete_async(s_shown);
        s_shown = NULL;
        panel_display_full_next();   /* the screen underneath comes back without ghosting */
    }
    free(s_qr);
    s_qr = NULL;
    s_stage = 0;
    free(s_now);
    s_now = NULL;
}

static void on_touch(lv_event_t *e)
{
    (void) e;
    dismiss();
}

static lv_obj_t *plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *f)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_black(), 0);
    return l;
}

static lv_color_t colour_of(char c)
{
    return lv_color_hex(c == 'r' ? 0xFF0000 : c == 'g' ? 0x00FF00 : 0x0000FF);
}

/* The digits, the arrow and the squares in one row; "this way up" under it. */
static void footer(lv_obj_t *root, const lv_font_t *digits, int y)
{
    const lv_font_t *cap = &lumilang_caption_12;
    lv_obj_t *row = plain(root);
    lv_obj_set_pos(row, s_lay.ax, y);
    lv_obj_set_size(row, s_lay.aw, digits->line_height + BFP_QR_PAD);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, digits->line_height / 3, 0);
    text(row, s_now->digits, digits);
    lv_obj_t *arrow = plain(row);
    int ah = digits->line_height * 2 / 3;
    lv_obj_set_size(arrow, ah, ah);
    lv_obj_add_event_cb(arrow, draw_arrow, LV_EVENT_DRAW_MAIN, NULL);
    if (s_now->colours[0] && !panel_display_is_epd()) {
        for (int i = 0; i < 3; i++) {
            lv_obj_t *sq = plain(row);
            lv_obj_set_size(sq, ah, ah);
            lv_obj_set_style_bg_color(sq, colour_of(s_now->colours[i]), 0);
            lv_obj_set_style_bg_opa(sq, LV_OPA_COVER, 0);
        }
    }
    lv_obj_t *up = text(root, "this way up", cap);
    lv_obj_set_width(up, s_lay.aw);
    lv_obj_set_style_text_align(up, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(up, s_lay.ax, y + digits->line_height + 2 * BFP_QR_PAD);
}

static void build(void)
{
    lv_display_t *disp = lv_display_get_default();
    int w = lv_display_get_horizontal_resolution(disp), h = lv_display_get_vertical_resolution(disp);
    bool round = !strcmp(lumilang_screen().shape, "round");
    const lv_font_t *fonts[] = {&lumilang_display_62, &lumilang_numeral_44, &lumilang_title_22};
    int heights[] = {fonts[0]->line_height, fonts[1]->line_height, fonts[2]->line_height};
    int region = round ? (w < h ? w : h) * 7071 / 10000 : h;
    const lv_font_t *digits = fonts[bfp_qr_pick_font(region, heights, 3)];
    bfp_qr_screen_t scr = {.w = w, .h = h, .round = round,
                           .footer_h = bfp_qr_footer_h(digits->line_height, lumilang_caption_12.line_height)};
    int modules = 0;
    if (s_now->url[0]) {
        s_qr = malloc(BFP_QR_BYTES);
        modules = s_qr ? bfp_qr_encode(s_now->url, s_qr) : 0;
        if (!modules) {
            ESP_LOGW(TAG, "the url did not encode - showing it as text");
        }
    }
    bfp_qr_layout(&scr, modules, &s_lay);
    lv_obj_t *root = s_shown;
    lv_obj_add_event_cb(root, draw_code, LV_EVENT_DRAW_MAIN, NULL);
    int y = s_lay.footer_y;
    if (!s_lay.code) {
        /* No code: the pick-from-the-list path (digits and arrow only), or a module under 2 px (the url as text). */
        if (s_now->url[0]) {
            lv_obj_t *u = text(root, s_now->url, &lumilang_body_17);
            lv_obj_set_width(u, s_lay.aw);
            lv_label_set_long_mode(u, LV_LABEL_LONG_MODE_WRAP);
            lv_obj_set_style_text_align(u, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_pos(u, s_lay.ax, s_lay.ay + BFP_QR_PAD);
        }
        y = s_lay.ay + (s_lay.ah - scr.footer_h) / 2;
    }
    footer(root, digits, y);
}

static void show(void)
{
    lv_obj_t *o = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(o, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, true);
    lv_obj_add_event_cb(o, on_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_set_user_data(o, (void *) "proof");   /* the name a tree dump and a scenario tap use */
    s_shown = o;
    s_since = esp_timer_get_time();
    panel_display_full_next();
    if (panel_display_is_epd()) {
        s_stage = 1;   /* white first, in its own full refresh */
        lv_refr_now(NULL);
        return;
    }
    build();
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
        build();
        panel_display_full_next();
        lv_obj_invalidate(s_shown);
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
