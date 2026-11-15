#pragma once
/* @req HW-73 @req HW-106
 * The picture of the board-settings test as one LumiLang document for every board: corner targets (touch) or corner
 * marks, a code and a dither strip (no touch). Its state places it on the glass and says which target shows,
 * where the last miss landed, the hint and the countdown. */
#include <stdbool.h>

#include "document_text.h"
#include "screen_confirm.h"

typedef enum { CONFIRM_HINT_ASK, CONFIRM_HINT_MISSED, CONFIRM_HINT_TYPE } confirm_hint_t;

/* What the picture shows now, beside the ask. */
typedef struct {
    confirm_hint_t hint;
    bool missed;          /* the miss marker shows at (miss_x, miss_y) */
    int miss_x, miss_y;
    int seconds;          /* the countdown; below 0 not drawn yet */
} confirm_view_t;

extern const char CONFIRM_PATTERN_DOCUMENT[];

/* The document's whole state, at load and at every change (a patch replaces it): where the targets and lines sit on
 * `geometry` and in which faces; only the target asked for shows, none once the test asks for digits; `paper`: one-bit
 * e-paper, which marks a miss in black and asks for patience instead of counting down. */
void confirm_pattern_state(document_text_t *out, const confirm_geometry_t *geometry, const confirm_ask_t *ask,
                           const confirm_view_t *view, bool paper);
