/* The tree dump's internal layout judgements (README.md); linking this file turns them on. @req UI-65 */
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_dump.h"

#include <string.h>

/* Not in lvgl.h's public surface: the decode LVGL's own label draw uses. */
#include "misc/lv_text_private.h"

/* Off the panel, where no scroller above it put it there on purpose. */
static bool node_offscreen(const lumilang_dump_record_t *row)
{
    if (row->scrolled) return false;
    int w = (int) lv_display_get_horizontal_resolution(NULL);
    int h = (int) lv_display_get_vertical_resolution(NULL);
    return row->area.x1 < 0 || row->area.y1 < 0 || row->area.x2 >= w || row->area.y2 >= h;
}

/* How far a row passes its parent's box, which is its plane's for a row under no record (lumilang_dump_extra_fn). */
static void clip_of(const lumilang_dump_record_t *row, int *dx, int *dy)
{
    *dx = *dy = 0;
    if (row->depth && !row->parent_scrolls) {
        const lv_area_t *box = &row->parent_box, *area = &row->area;
        *dx = LV_MAX(0, (int) area->x2 - (int) box->x2) + LV_MAX(0, (int) box->x1 - (int) area->x1);
        *dy = LV_MAX(0, (int) area->y2 - (int) box->y2) + LV_MAX(0, (int) box->y1 - (int) area->y1);
    }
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

/* @lv-obj-del DP1 inside_scrollable,judged_object,judged_record: lv_obj_get_parent lv_obj_has_flag*2 lv_obj_get_coords -> extra_fields */
/* @lv-obj-del DP1 judged_object: lv_obj_get_style_flex_grow lv_obj_get_layer_type -> extra_fields */
static void extra_fields(const lumilang_dump_record_t *row, FILE *out)
{
    const lv_area_t *area = &row->area;
    int dx, dy;
    clip_of(row, &dx, &dy);
    if (dx || dy) fprintf(out, ",\"clip\":[%d,%d]", dx, dy);
    if (row->starved) fputs(",\"starved\":true", out);
    if (node_offscreen(row)) fputs(",\"off\":true", out);
    if (row->grab_pad >= 0) {
        fprintf(out, ",\"grab\":[%d,%d,%d,%d]", (int) area->x1 - row->grab_pad, (int) area->y1 - row->grab_pad,
                (int) lv_area_get_width(area) + 2 * row->grab_pad, (int) lv_area_get_height(area) + 2 * row->grab_pad);
    }
    /* A transformed node is drawn through one ARGB layer allocated whole: its box and 5 px a side (#1173). */
    if (row->transformed)
        fprintf(out, ",\"layer_bytes\":%d", ((int) lv_area_get_width(area) + 10) * ((int) lv_area_get_height(area) + 10) * 4);
    char gap[64], esc[128];
    glyph_gaps(row->text_font ? row->text_font : row->font, row->text, gap, sizeof gap);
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
