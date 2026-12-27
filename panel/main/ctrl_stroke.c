/* @req LAB-23
 * @req DEV-20
 * @req UI-2
 * @req UI-3
 *
 * See ctrl_stroke.h. A stroke is driven by LVGL reading it, never by a timer:
 * the press is held from its first read and ends with a release LVGL read. */
#include "ctrl_stroke.h"

#include <string.h>

#define Q_DEPTH       6
#define TAP_HOLD_MS   150      /* five LVGL input periods */
#define SWIPE_MIN_MS  40
#define HELD_IDLE_MS  30000    /* a DOWN whose UP never came */
#define STUCK_MS      60000

typedef struct {
    uint8_t kind, quiet;
#if PANEL_HAND_PRESS
    bool guest;
#endif
    int16_t x, y, x1, y1;
    uint16_t ms, hold;
} op_t;

enum { PH_NONE, PH_REL0, PH_DOWN };

static op_t s_q[Q_DEPTH];
static unsigned s_qn;

static struct {
    op_t op;
    uint8_t phase;
    bool saw_press, hold_said;
    int x, y;
    uint32_t t0, t_act;
} s_cur;

static stroke_pt_t s_last;      /* what LVGL was given last */
static bool s_latched;          /* hardware was pressed when a stroke ended: ignored until it lifts */
static stroke_note_t s_note;
static bool s_note_due;

static struct { bool pressed, warned; uint32_t since; } s_hw;

/* The queue is pushed from the transport's task and played on LVGL's; the
 * firmware overrides these with a critical section. */
__attribute__((weak)) void stroke_lock(void) {}
__attribute__((weak)) void stroke_unlock(void) {}

void stroke_reset(void)
{
    memset(&s_cur, 0, sizeof(s_cur));
    memset(&s_hw, 0, sizeof(s_hw));
    s_last = (stroke_pt_t) { 0 };
    s_qn = 0;
    s_latched = s_note_due = false;
}

/* A stroke one of a guest's touched is a guest's. */
#if PANEL_HAND_PRESS
#define TAINT(stroke, by) ((stroke).guest |= (by).guest)
#else
#define TAINT(stroke, by) ((void) 0)
#endif

static op_t op_of(stroke_kind_t k, int x, int y, int x1, int y1, int ms, int hold_ms, bool quiet)
{
    return (op_t) { .kind = (uint8_t) k, .quiet = quiet, .x = (int16_t) x, .y = (int16_t) y,
                    .x1 = (int16_t) x1, .y1 = (int16_t) y1,
                    .ms = (uint16_t) (ms < SWIPE_MIN_MS ? SWIPE_MIN_MS : ms > 65535 ? 65535 : ms),
                    .hold = (uint16_t) (hold_ms < 0 ? 0 : hold_ms > 65535 ? 65535 : hold_ms) };
}

static bool push(op_t op)
{
    stroke_lock();
    /* The VNC bridge sends a MOVE per 20 ms; they must not fill the queue. */
    bool merge = op.kind == STROKE_MOVE && s_qn && s_q[s_qn - 1].kind == STROKE_MOVE;
    bool ok = merge || s_qn < Q_DEPTH;
    if (merge) {
        TAINT(op, s_q[s_qn - 1]);
        s_q[s_qn - 1] = op;
    } else if (ok) {
        s_q[s_qn++] = op;
    }
    stroke_unlock();
    return ok;
}

bool stroke_push(stroke_kind_t k, int x, int y, int x1, int y1, int ms, int hold_ms, bool quiet)
{
    return push(op_of(k, x, y, x1, y1, ms, hold_ms, quiet));
}

#if PANEL_HAND_PRESS
static bool s_read_guest;

bool stroke_push_guest(stroke_kind_t k, int x, int y, int x1, int y1, int ms, int hold_ms)
{
    op_t op = op_of(k, x, y, x1, y1, ms, hold_ms, false);
    op.guest = true;
    return push(op);
}

bool stroke_guest_waits(void)
{
    stroke_lock();
    bool any = s_cur.phase != PH_NONE && s_cur.op.guest;
    for (unsigned at = 0; at < s_qn; at++) {
        any |= s_q[at].guest;
    }
    stroke_unlock();
    return any;
}

bool stroke_guest_read(void)
{
    return s_read_guest;
}

bool stroke_drop_guest(void)
{
    stroke_lock();
    unsigned kept = 0;
    for (unsigned at = 0; at < s_qn; at++) {
        if (!s_q[at].guest) {
            s_q[kept++] = s_q[at];
        }
    }
    s_qn = kept;
    bool playing = s_cur.phase != PH_NONE && s_cur.op.guest;
    if (playing) {
        s_cur.phase = PH_NONE;
    }
    stroke_unlock();
    return playing && s_last.pressed;
}
#endif

static void pop(void)
{
    s_qn--;
    memmove(s_q, s_q + 1, s_qn * sizeof(s_q[0]));
}

static void note(const char *name, bool quiet)
{
    s_note = (stroke_note_t) { name, quiet };
    s_note_due = true;
}

/* Start the next stroke; a MOVE or UP with no stroke to act on is dropped. */
static bool begin(uint32_t now)
{
    while (s_qn) {
        op_t op = s_q[0];
        pop();
        if (op.kind == STROKE_MOVE || op.kind == STROKE_UP) {
            continue;
        }
        s_cur.op = op;
        s_cur.x = op.x;
        s_cur.y = op.y;
        s_cur.saw_press = s_cur.hold_said = false;
        s_cur.t_act = now;
        s_cur.phase = s_last.pressed ? PH_REL0 : PH_DOWN;
        return true;
    }
    return false;
}

/* Whether the stroke has run its course at this read. */
static bool finished(uint32_t now)
{
    if (s_cur.op.kind == STROKE_TAP) {
        return now - s_cur.t0 >= TAP_HOLD_MS;
    }
    if (s_cur.op.kind == STROKE_SWIPE) {
        uint32_t el = now - s_cur.t0;
        uint32_t ms = s_cur.op.ms;
        uint32_t at = el < ms ? el : ms;
        s_cur.x = s_cur.op.x + (s_cur.op.x1 - s_cur.op.x) * (int) at / (int) ms;
        s_cur.y = s_cur.op.y + (s_cur.op.y1 - s_cur.op.y) * (int) at / (int) ms;
        if (el < ms) {
            return false;
        }
        if (s_cur.op.hold && !s_cur.hold_said) {
            s_cur.hold_said = true;
            s_cur.t_act = now;
            note("SWIPEHOLD", false);
        }
        return now - s_cur.t_act >= s_cur.op.hold;
    }
    /* DOWN: MOVEs steer it, UP ends it, any other stroke ends it first. */
    while (s_qn && s_q[0].kind == STROKE_MOVE) {
        s_cur.x = s_q[0].x;
        s_cur.y = s_q[0].y;
        s_cur.t_act = now;
        TAINT(s_cur.op, s_q[0]);
        pop();
    }
    if (s_qn) {
        TAINT(s_cur.op, s_q[0]);
        if (s_q[0].kind == STROKE_UP) {
            pop();
        }
        return true;
    }
    return now - s_cur.t_act >= HELD_IDLE_MS;
}

static bool read_locked(uint32_t now, stroke_pt_t hw, stroke_pt_t *out)
{
    if (!hw.pressed) {
        s_latched = false;
    }
    if (s_cur.phase == PH_NONE && !begin(now)) {
        s_last = hw;
        if (!s_latched) {
            return false;
        }
        s_last.pressed = false;
        *out = s_last;
        return true;
    }

    if (s_cur.phase == PH_REL0) {
        *out = (stroke_pt_t) { false, s_last.x, s_last.y };
        s_cur.phase = PH_DOWN;
    } else if (!s_cur.saw_press) {
        s_cur.saw_press = true;
        s_cur.t0 = s_cur.t_act = now;
        *out = (stroke_pt_t) { true, s_cur.x, s_cur.y };
    } else if (!finished(now)) {
        *out = (stroke_pt_t) { true, s_cur.x, s_cur.y };
    } else {
        *out = (stroke_pt_t) { false, s_cur.x, s_cur.y };
        if (s_cur.op.kind == STROKE_TAP) {
            note("TAPEND", s_cur.op.quiet);
        } else if (s_cur.op.kind == STROKE_SWIPE) {
            note("SWIPEEND", false);
        }
        s_cur.phase = PH_NONE;
        s_latched = hw.pressed;
    }
    s_last = *out;
    return true;
}

bool stroke_read(uint32_t now, stroke_pt_t hw, stroke_pt_t *out)
{
    stroke_lock();
    bool owned = read_locked(now, hw, out);
#if PANEL_HAND_PRESS
    s_read_guest = owned && s_cur.op.guest;
#endif
    stroke_unlock();
    return owned;
}

bool stroke_take_note(stroke_note_t *n)
{
    stroke_lock();
    bool due = s_note_due;
    if (due) {
        s_note_due = false;
        *n = s_note;
    }
    stroke_unlock();
    return due;
}

/* Called from the read callback alone, so it needs no lock. */
bool stroke_stuck(uint32_t now, stroke_pt_t hw, unsigned *secs)
{
    if (!hw.pressed) {
        s_hw.pressed = s_hw.warned = false;
        return false;
    }
    if (!s_hw.pressed) {
        s_hw.pressed = true;
        s_hw.since = now;
    }
    if (!s_hw.warned && now - s_hw.since >= STUCK_MS) {
        s_hw.warned = true;
        *secs = (now - s_hw.since) / 1000;
        return true;
    }
    return false;
}
