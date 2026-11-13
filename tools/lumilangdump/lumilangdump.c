/* The tree dump's internal layout judgements (README.md); linking this file turns them on. @req UI-65 */
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_dump.h"

#include <string.h>

/* Not in lvgl.h's public surface: the decode LVGL's own label draw uses, and the layer a widget is drawn through. */
#include "misc/lv_text_private.h"
#include "core/lv_obj_draw_private.h"

/* A scrollable ancestor's content is off-panel or past its parent on purpose; `parent` and up. */
static bool inside_scrollable(lv_obj_t *parent)
{
    for (lv_obj_t *ancestor = parent; ancestor; ancestor = lv_obj_get_parent(ancestor)) {
        if (lv_obj_has_flag(ancestor, LV_OBJ_FLAG_SCROLLABLE)) return true;
    }
    return false;
}

/* What a node is judged against, read off its object or carried by a record's row; `grab_pad` -1: no press target. */
typedef struct {
    lv_area_t parent_box;
    bool has_parent, parent_scrolls, scrolled, starved, transformed;
    int32_t grab_pad;
} judged_t;

static judged_t judged_object(lv_obj_t *widget, lv_obj_t *parent, const lv_area_t *area)
{
    judged_t judged = { .has_parent = parent != NULL, .grab_pad = -1 };
    if (parent) {
        lv_obj_get_coords(parent, &judged.parent_box);
        judged.parent_scrolls = lv_obj_has_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    }
    judged.scrolled = inside_scrollable(parent);
    /* `starved` needs flex_grow: a bare w<=0/h<=0 is also an empty auto-sized label. A text run (`widget` NULL) grows none. */
    judged.starved = widget && lv_obj_get_style_flex_grow(widget, LV_PART_MAIN) > 0
                   && (lv_area_get_width(area) <= 0 || lv_area_get_height(area) <= 0);
    judged.transformed = widget && lv_obj_get_layer_type(widget) == LV_LAYER_TYPE_TRANSFORM;
    if (widget && !lumilang_node_grab_area(widget, &judged.grab_pad)) judged.grab_pad = -1;
    return judged;
}

#if LUMILANG_RECORDS
static judged_t judged_record(lv_obj_t *parent, const lv_area_t *area, const lumilang_dump_record_t *record)
{
    judged_t judged = judged_object(NULL, parent, area);   /* a row under no record: the object that draws it is its parent */
    if (record->parent >= 0) {
        judged.parent_box = record->parent_box;
        judged.parent_scrolls = record->parent_scrolls;
    }
    judged.scrolled |= record->scrolled;
    judged.starved = record->starved;
    judged.transformed = record->transformed;
    judged.grab_pad = record->grab_pad;
    return judged;
}
#endif

static bool node_offscreen(const judged_t *judged, const lv_area_t *area)
{
    if (judged->scrolled) return false;
    int w = (int) lv_display_get_horizontal_resolution(NULL);
    int h = (int) lv_display_get_vertical_resolution(NULL);
    return area->x1 < 0 || area->y1 < 0 || area->x2 >= w || area->y2 >= h;
}

static void clip_of(const judged_t *judged, const lv_area_t *area, int *dx, int *dy)
{
    *dx = *dy = 0;
    if (judged->has_parent && !judged->parent_scrolls) {
        const lv_area_t *box = &judged->parent_box;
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

#if LUMILANG_RECORDS
static void extra_fields(lv_obj_t *widget, lv_obj_t *parent, const lv_area_t *area, const char *text, const lv_font_t *font,
                         const lumilang_dump_record_t *record, FILE *out)
{
    judged_t judged = record ? judged_record(parent, area, record) : judged_object(widget, parent, area);
#else
static void extra_fields(lv_obj_t *widget, lv_obj_t *parent, const lv_area_t *area, const char *text, const lv_font_t *font,
                         FILE *out)
{
    judged_t judged = judged_object(widget, parent, area);
#endif
    int dx, dy;
    clip_of(&judged, area, &dx, &dy);
    if (dx || dy) fprintf(out, ",\"clip\":[%d,%d]", dx, dy);
    if (judged.starved) fputs(",\"starved\":true", out);
    if (node_offscreen(&judged, area)) fputs(",\"off\":true", out);
    if (judged.grab_pad >= 0) {
        fprintf(out, ",\"grab\":[%d,%d,%d,%d]", (int) area->x1 - (int) judged.grab_pad, (int) area->y1 - (int) judged.grab_pad,
                (int) lv_area_get_width(area) + 2 * (int) judged.grab_pad, (int) lv_area_get_height(area) + 2 * (int) judged.grab_pad);
    }
    /* A transformed node is drawn through one ARGB layer allocated whole: its box and 5 px a side (#1173). */
    if (judged.transformed)
        fprintf(out, ",\"layer_bytes\":%d", ((int) lv_area_get_width(area) + 10) * ((int) lv_area_get_height(area) + 10) * 4);
    char gap[64], esc[128];
    glyph_gaps(font, text, gap, sizeof gap);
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
