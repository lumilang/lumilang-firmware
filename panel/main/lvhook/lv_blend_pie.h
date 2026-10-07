/* esp32s3: LVGL's RGB565 fills, fills through a mask and copies on the PIE vector unit (lv_blend_pie.c),
 * through LVGL's LV_DRAW_SW_ASM_CUSTOM hooks. Also included from lv_conf_internal.h: declarations only. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct _lv_draw_sw_blend_fill_dsc_t;
struct _lv_draw_sw_blend_image_dsc_t;

/* Each returns LV_RESULT_OK when it drew, LV_RESULT_INVALID to leave the area to LVGL's scalar loop. */
int lv_blend_pie_fill(struct _lv_draw_sw_blend_fill_dsc_t *dsc);
int lv_blend_pie_fill_opa(struct _lv_draw_sw_blend_fill_dsc_t *dsc);
int lv_blend_pie_fill_mask(struct _lv_draw_sw_blend_fill_dsc_t *dsc);
int lv_blend_pie_copy(struct _lv_draw_sw_blend_image_dsc_t *dsc);

/* n RGB565 pixels at p: c over them at opa (a fill from LV_OPA_MAX). False when it did nothing (short or off). */
bool lv_blend_pie_row(uint16_t *p, int32_t n, uint16_t c, uint8_t opa);

/* The kernels against the scalar mix on a fixed pattern, once; a mismatch leaves the scalar path (log once). */
bool lv_blend_pie_ok(void);
void lv_blend_pie_force(bool on);   /* tests: compare against LVGL's own loops */

#define LV_DRAW_SW_COLOR_BLEND_TO_RGB565(dsc) lv_blend_pie_fill(dsc)
#define LV_DRAW_SW_COLOR_BLEND_TO_RGB565_WITH_OPA(dsc) lv_blend_pie_fill_opa(dsc)
#define LV_DRAW_SW_COLOR_BLEND_TO_RGB565_WITH_MASK(dsc) lv_blend_pie_fill_mask(dsc)
#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB565(dsc) lv_blend_pie_copy(dsc)

#ifdef __cplusplus
}
#endif
