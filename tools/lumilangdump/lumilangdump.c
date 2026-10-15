/* The tree dump's internal layout judgements (README.md); linking this file turns them on. @req UI-65 */
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_dump.h"

#include <string.h>

/* Not in lvgl.h's public surface: the decode LVGL's own label draw uses, and the layer a widget is drawn through. */
#include "misc/lv_text_private.h"
#include "core/lv_obj_draw_private.h"

/* A scrollable ancestor's content is off-panel or past its parent on purpose. */
static bool inside_scrollable(lv_obj_t *obj)
{
    for (lv_obj_t *a = lv_obj_get_parent(obj); a; a = lv_obj_get_parent(a)) {
        if (lv_obj_has_flag(a, LV_OBJ_FLAG_SCROLLABLE)) return true;
    }
    return false;
}

static bool node_offscreen(lv_obj_t *obj, const lv_area_t *a)
{
    if (inside_scrollable(obj)) return false;
    int w = (int) lv_display_get_horizontal_resolution(NULL);
    int h = (int) lv_display_get_vertical_resolution(NULL);
    return a->x1 < 0 || a->y1 < 0 || a->x2 >= w || a->y2 >= h;
}

/* `starved` needs flex_grow: a bare w<=0/h<=0 is also an empty auto-sized label. */
static void clip_of(lv_obj_t *obj, const lv_area_t *a, int *dx, int *dy, bool *starved)
{
    *dx = *dy = 0;
    lv_obj_t *parent = lv_obj_get_parent(obj);
    if (parent && !lv_obj_has_flag(parent, LV_OBJ_FLAG_SCROLLABLE)) {
        lv_area_t p;
        lv_obj_get_coords(parent, &p);
        *dx = LV_MAX(0, (int) a->x2 - (int) p.x2) + LV_MAX(0, (int) p.x1 - (int) a->x1);
        *dy = LV_MAX(0, (int) a->y2 - (int) p.y2) + LV_MAX(0, (int) p.y1 - (int) a->y1);
    }
    *starved = lv_obj_get_style_flex_grow(obj, LV_PART_MAIN) > 0
             && (lv_area_get_width(a) <= 0 || lv_area_get_height(a) <= 0);
}

/* The UTF-8 bytes of `text` that `font` (the text owner's, not an ancestor's) has no glyph for. */
static void glyph_gaps(const lv_font_t *font, const char *text, char *out, size_t cap)
{
    out[0] = '\0';
    if (!font || !text || !*text) return;
    size_t o = 0;
    uint32_t i = 0;
    for (;;) {
        uint32_t prev_i = i;
        uint32_t cp = lv_text_encoded_next(text, &i);
        if (!cp || i == prev_i) break;
        lv_font_glyph_dsc_t dsc;
        if (lv_font_get_glyph_dsc(font, &dsc, cp, 0)) continue;
        size_t n = i - prev_i;
        if (o + n >= cap - 1) break;
        memcpy(out + o, text + prev_i, n);
        o += n;
    }
    out[o] = '\0';
}

static void extra_fields(lv_obj_t *obj, const lv_area_t *a, const char *text, lv_obj_t *owner, FILE *out)
{
    int dx, dy;
    bool starved;
    clip_of(obj, a, &dx, &dy, &starved);
    if (dx || dy) fprintf(out, ",\"clip\":[%d,%d]", dx, dy);
    if (starved) fputs(",\"starved\":true", out);
    if (node_offscreen(obj, a)) fputs(",\"off\":true", out);
    int32_t pad_x, pad_y;
    if (lumilang_node_grab_area(obj, &pad_x, &pad_y)) {
        fprintf(out, ",\"grab\":[%d,%d,%d,%d]", (int) a->x1 - (int) pad_x, (int) a->y1 - (int) pad_y,
                (int) lv_area_get_width(a) + 2 * (int) pad_x, (int) lv_area_get_height(a) + 2 * (int) pad_y);
    }
    /* A transformed widget is drawn through one ARGB layer allocated whole: its box and 5 px a side (#1173). */
    if (lv_obj_get_layer_type(obj) == LV_LAYER_TYPE_TRANSFORM)
        fprintf(out, ",\"layer_bytes\":%d", ((int) lv_area_get_width(a) + 10) * ((int) lv_area_get_height(a) + 10) * 4);
    char gap[64], esc[128];
    glyph_gaps(owner ? lv_obj_get_style_text_font(owner, LV_PART_MAIN) : NULL, text, gap, sizeof gap);
    if (gap[0]) {
        lumilang_json_escape(esc, sizeof esc, gap);
        fprintf(out, ",\"glyph_gap\":\"%s\"", esc);
    }
}

/* Firmware links this from a static archive: its CMake passes -u lumilangdump_register so it is pulled in. */
__attribute__((constructor)) void lumilangdump_register(void)
{
    lumilang_dump_extra_fn = extra_fields;
}
