/* --density 2's LVGL theme: the default theme sized for the 1x panel, every
 * length in it doubled, so a widget lumilang leaves to the theme (a gap, a
 * padding) lays out exactly 2x. LV_DPX() rounds, so asking the theme for 2x
 * the dpi would land a pixel off; and its size class reads the resolution.
 * Host and wasm builds only (lumilang.h's LUMILANG_DENSITY). */
#include "density_theme.h"

#include "core/lv_obj_private.h"
#include "core/lv_obj_style_private.h"

LV_FONT_DECLARE(lv_font_montserrat_14)
LV_FONT_DECLARE(lv_font_montserrat_28)

static const lv_style_prop_t LENGTHS[] = {
    LV_STYLE_WIDTH, LV_STYLE_MIN_WIDTH, LV_STYLE_MAX_WIDTH,
    LV_STYLE_HEIGHT, LV_STYLE_MIN_HEIGHT, LV_STYLE_MAX_HEIGHT, LV_STYLE_LENGTH,
    LV_STYLE_X, LV_STYLE_Y, LV_STYLE_TRANSLATE_X, LV_STYLE_TRANSLATE_Y,
    LV_STYLE_TRANSFORM_WIDTH, LV_STYLE_TRANSFORM_HEIGHT,
    LV_STYLE_PAD_TOP, LV_STYLE_PAD_BOTTOM, LV_STYLE_PAD_LEFT, LV_STYLE_PAD_RIGHT,
    LV_STYLE_PAD_ROW, LV_STYLE_PAD_COLUMN,
    LV_STYLE_MARGIN_TOP, LV_STYLE_MARGIN_BOTTOM, LV_STYLE_MARGIN_LEFT, LV_STYLE_MARGIN_RIGHT,
    LV_STYLE_RADIUS, LV_STYLE_BORDER_WIDTH, LV_STYLE_OUTLINE_WIDTH, LV_STYLE_OUTLINE_PAD,
    LV_STYLE_SHADOW_WIDTH, LV_STYLE_SHADOW_OFFSET_X, LV_STYLE_SHADOW_OFFSET_Y, LV_STYLE_SHADOW_SPREAD,
    LV_STYLE_LINE_WIDTH, LV_STYLE_LINE_DASH_WIDTH, LV_STYLE_LINE_DASH_GAP, LV_STYLE_ARC_WIDTH,
    LV_STYLE_TEXT_LETTER_SPACE, LV_STYLE_TEXT_LINE_SPACE,
};

enum { TWINS_MAX = 128 };
static struct { const lv_style_t *one; lv_style_t two; } s_twin[TWINS_MAX];
static unsigned s_n;
static int s_d = 1;
static lv_theme_t *s_theme;

static bool is_twin(const lv_style_t *s)
{
    return s >= &s_twin[0].two && s <= &s_twin[TWINS_MAX - 1].two;
}

static lv_style_t *twin_of(const lv_style_t *one)
{
    for (unsigned i = 0; i < s_n; i++)
        if (s_twin[i].one == one) return &s_twin[i].two;
    if (s_n == TWINS_MAX) return NULL;
    lv_style_t *two = &s_twin[s_n].two;
    s_twin[s_n++].one = one;
    lv_style_init(two);
    lv_style_copy(two, one);
    lv_style_value_t v;
    for (size_t k = 0; k < sizeof LENGTHS / sizeof LENGTHS[0]; k++) {
        if (lv_style_get_prop(one, LENGTHS[k], &v) != LV_STYLE_RES_FOUND) continue;
        if (!LV_COORD_IS_PX(v.num) || v.num >= LV_RADIUS_CIRCLE) continue;
        v.num *= s_d;
        lv_style_set_prop(two, LENGTHS[k], v);
    }
    if (lv_style_get_prop(one, LV_STYLE_TEXT_FONT, &v) == LV_STYLE_RES_FOUND && v.ptr == &lv_font_montserrat_14) {
        v.ptr = &lv_font_montserrat_28;
        lv_style_set_prop(two, LV_STYLE_TEXT_FONT, v);
    }
    return two;
}

/* After the default theme's own apply: only its styles are on the object yet. */
static void apply_twice(lv_theme_t *th, lv_obj_t *obj)
{
    (void) th;
    bool moved = false;
    for (uint32_t i = 0; i < obj->style_cnt; i++) {
        lv_obj_style_t *s = &obj->styles[i];
        if (s->is_local || s->is_trans || is_twin(s->style)) continue;
        lv_style_t *two = twin_of(s->style);
        if (two) { s->style = two; moved = true; }
    }
    if (moved) lv_obj_refresh_style(obj, LV_PART_ANY, LV_STYLE_PROP_ANY);
}

/* Called on a display created at the 1x size, whose default theme has sized
 * itself for that panel: the display grows to w x h without re-sizing it. */
void density_theme(lv_display_t *disp, int d, int32_t w, int32_t h)
{
    lv_theme_t *base = lv_display_get_theme(disp);
    for (uint32_t i = lv_display_get_event_count(disp); i-- > 0;) {
        lv_event_dsc_t *e = lv_display_get_event_dsc(disp, i);
        if (e && lv_event_dsc_get_user_data(e) == base) lv_display_remove_event(disp, i);
    }
    lv_display_set_resolution(disp, w, h);
    /* The base theme re-sizes its styles in place for each display: twins hold one. */
    for (unsigned i = 0; i < s_n; i++) lv_style_reset(&s_twin[i].two);
    s_n = 0;
    s_d = d;
    if (!s_theme) s_theme = lv_theme_create();
    lv_theme_set_parent(s_theme, base);
    lv_theme_set_apply_cb(s_theme, apply_twice);
    lv_display_set_theme(disp, s_theme);
}
