/* esp32s3: the RGB565 colour row (LVGL's fills and LumiLang's spans), fills through a mask and copies on the PIE vector
 * unit (lv_blend_pie.c), through LVGL's LV_DRAW_SW_ASM_CUSTOM hooks. Also included from lv_conf_internal.h, before LVGL's types are defined. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct _lv_draw_sw_blend_fill_dsc_t;
struct _lv_draw_sw_blend_image_dsc_t;

/* Each returns LV_RESULT_OK when it drew, LV_RESULT_INVALID to leave the area to LVGL's scalar loop. */
int lv_blend_pie_fill_mask(struct _lv_draw_sw_blend_fill_dsc_t *dsc);
int lv_blend_pie_copy(struct _lv_draw_sw_blend_image_dsc_t *dsc);

/* `height` rows of `width` RGB565 pixels from `pixels`, `stride` bytes apart: `colour` over them at `opacity` (a fill from
 * LV_OPA_MAX). Called only with the vectors on (lv_blend_pie_on()); true. */
bool lv_blend_pie_rows(uint16_t *pixels, int32_t width, int32_t height, int32_t stride, uint16_t colour, uint8_t opacity);

/* The kernels against the scalar mix on a fixed pattern, once; a mismatch leaves the scalar path (log once). */
bool lv_blend_pie_ok(void);
extern int8_t lv_blend_pie_state;   /* 1 on, 0 off, -1 not checked yet */
/* Whether the vectors are on, a load and a compare once checked: the hook below asks before it calls. */
static inline bool lv_blend_pie_on(void) { return lv_blend_pie_state > 0 || (lv_blend_pie_state < 0 && lv_blend_pie_ok()); }
void lv_blend_pie_force(bool on);   /* tests: compare against LVGL's own loops */

/* color_fill_rgb565.h's one hook. An LVGL area takes the vectors from 16 px, as its fill hooks did; a LumiLang span (one row)
 * from 16 px at an opacity and from 64 px opaque (QEMU -icount, #1782): the same pixels reach the vectors as before. */
#define LV_DRAW_SW_COLOR_FILL_RGB565(dest, w, h, stride, color16, opa, area) \
    ((w) >= 16 && ((area) || (opa) < LV_OPA_MAX || (w) >= 64) && lv_blend_pie_on() && lv_blend_pie_rows(dest, w, h, stride, color16, opa))
#define LV_DRAW_SW_COLOR_BLEND_TO_RGB565_WITH_MASK(dsc) lv_blend_pie_fill_mask(dsc)
#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB565(dsc) lv_blend_pie_copy(dsc)

#ifdef __cplusplus
}
#endif
