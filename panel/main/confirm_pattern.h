#pragma once
/* @req HW-73 @req HW-106
 * The picture of the board-settings test: corner targets (touch) or corner marks, a code and a dither strip (no touch).
 * LVGL and LumiLang's text object only, so panel/test/test_epd_frame.c draws it exactly as the glass gets it. */
#include <stdbool.h>

#include "lvgl.h"
#include "screen_confirm.h"

typedef struct {
    lv_obj_t *targets[CONFIRM_CORNERS];   /* touch only */
    lv_obj_t *miss;                       /* where the last miss landed; touch only */
    lv_obj_t *hint;                       /* what to do */
    lv_obj_t *countdown;
    lv_obj_t *code, *strip;               /* no touch only */
} confirm_pattern_t;

/* Fills `root` for the ask's input; `paper`: one-bit e-paper, drawn once and told to be patient. */
void confirm_pattern_build(confirm_pattern_t *pattern, lv_obj_t *root, const confirm_geometry_t *geometry,
                           const confirm_ask_t *ask, bool paper);
/* Only the target the person is asked for is shown. */
void confirm_pattern_paint(const confirm_pattern_t *pattern, const confirm_ask_t *ask);
/* The countdown line: seconds left (e-paper without touch says to wait instead, once). */
void confirm_pattern_seconds(const confirm_pattern_t *pattern, const confirm_ask_t *ask, int left, bool paper);
