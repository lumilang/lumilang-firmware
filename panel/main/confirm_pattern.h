#pragma once
/* @req HW-73 @req HW-106
 * The picture of the board-settings test as a LumiLang document: corner targets (touch) or corner marks, a code and a
 * dither strip (no touch). Its state says which target shows, where the last miss landed, the hint and the countdown, so
 * a press or a second patches it instead of building it again. */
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

/* The document for the ask's input on `geometry`; `paper`: one-bit e-paper, which marks a miss in black. */
void confirm_pattern_document(document_text_t *out, const confirm_geometry_t *geometry, const confirm_ask_t *ask, bool paper);
/* Its state: only the target the person is asked for shows, none once the test asks for digits; `paper` asks for
 * patience instead of counting down. */
void confirm_pattern_state(document_text_t *out, const confirm_geometry_t *geometry, const confirm_ask_t *ask,
                           const confirm_view_t *view, bool paper);
