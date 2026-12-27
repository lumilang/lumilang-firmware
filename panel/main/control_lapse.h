#pragma once
/* @req DEV-41 @req NET-3 - when an agent took control of the panel, whether it has stopped, and which lines only read. */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* Written by whichever task feeds a verb (console, dn/ctrl, the OTA chunks on the MQTT task), read by the display task. */
typedef struct {
    atomic_bool taken;              /* stored after last_ms with release: a reader that sees it set sees its stamp */
    _Atomic uint32_t last_ms;
} control_lapse_t;

/* Applies one control line (without its #tag or ! prefix) at `now_ms`: a control verb takes or keeps control,
 * FOLLOW RELEASE gives it up, anything else changes nothing. */
void control_lapse_see(control_lapse_t *lapse, const char *line, uint32_t now_ms);

/* True once control was taken and `limit_ms` have passed since the last control verb. A stamp later than `now_ms` (a verb
 * on another task after the caller read its clock) is not due; so `limit_ms` must stay below 2^31 ms. */
bool control_lapse_due(const control_lapse_t *lapse, uint32_t now_ms, uint32_t limit_ms);

/* True when a transport's line (#tag and ! allowed) only reads the panel, or only shows on its glass (WAKE, ROTATE),
 * so it owes the console strip no line; the
 * definition cap_control's weak one stands in for. @req NET-3 */
bool cap_control_reads_only(const char *line);
