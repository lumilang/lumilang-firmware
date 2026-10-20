#pragma once
/* @req DEV-41 - when an agent took control of the panel, and whether it has stopped controlling it. */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    volatile bool taken;            /* written by the task that feeds a verb, read by the display task */
    volatile uint32_t last_ms;
} control_lapse_t;

/* Applies one control line (without its #tag or ! prefix) at `now_ms`: a control verb takes or keeps control,
 * FOLLOW RELEASE gives it up, anything else changes nothing. */
void control_lapse_see(control_lapse_t *lapse, const char *line, uint32_t now_ms);

/* True once control was taken and `limit_ms` have passed since the last control verb. */
bool control_lapse_due(const control_lapse_t *lapse, uint32_t now_ms, uint32_t limit_ms);
