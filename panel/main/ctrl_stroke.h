/* @req LAB-23
 * @req DEV-20
 *
 * The injected pointer: strokes the control channel queues and the input
 * device's read callback plays. No LVGL, no ESP-IDF, so a host test drives it.
 * Pushes and reads run on different tasks: stroke_lock/stroke_unlock are weak
 * no-ops that the firmware overrides with a critical section. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { STROKE_TAP, STROKE_DOWN, STROKE_MOVE, STROKE_UP, STROKE_SWIPE } stroke_kind_t;

typedef struct { bool pressed; int x, y; } stroke_pt_t;

/* x1,y1,ms,hold_ms are SWIPE's; ms is clamped to 40..65535, hold_ms to 0..65535. */
bool stroke_push(stroke_kind_t k, int x, int y, int x1, int y1, int ms, int hold_ms, bool quiet);

#if PANEL_HAND_PRESS
/* What is pushed next is an AI agent's (ctrl_guest.h), or no longer; whatever a guest's stroke touches becomes one. @req SEC-29 */
bool stroke_push_guest(stroke_kind_t k, int x, int y, int x1, int y1, int ms, int hold_ms);
/* Whether one waits or plays. */
bool stroke_guest_waits(void);
/* Whether the last read was one's. */
bool stroke_guest_read(void);
/* None waits or plays any more; true when one was held down, whose press the caller cancels. */
bool stroke_drop_guest(void);
#endif

/* One LVGL input read. true: a stroke owns the pointer and *out is what LVGL
 * reads; false: pass the hardware through. */
bool stroke_read(uint32_t now_ms, stroke_pt_t hw, stroke_pt_t *out);

typedef struct {
    const char *name;   /* "TAPEND", "SWIPEHOLD" or "SWIPEEND" */
    bool quiet;
} stroke_note_t;

/* The event the last read produced, once. Call after the LVGL handler that
 * made the read, so a click is processed before it is announced. */
bool stroke_take_note(stroke_note_t *n);

/* true once per press the hardware has reported for 60 s; *secs is how long. */
bool stroke_stuck(uint32_t now_ms, stroke_pt_t hw, unsigned *secs);

void stroke_reset(void);
void stroke_lock(void);
void stroke_unlock(void);
