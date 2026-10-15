/*
 * The recogniser. Pure: no LVGL, no ESP-IDF, no clock of its own.
 *
 * @req UI-3
 *
 * Read gesture.h first - the rule that a strip is a motion filter rather than
 * a touch surface is the whole design, and everything here is that rule
 * expressed as a state machine.
 *
 * The state machine is four states and it is worth naming what each one costs
 * the app underneath:
 *
 *   IDLE   nothing. The app has the pointer and always did.
 *   WATCH  nothing. The press was in a strip; the app still has the pointer
 *          and does not know this state exists. Most presses in a strip end
 *          here and go back to IDLE, because most of them are taps.
 *   DRAG   the app has lost the pointer. This is the only transition that
 *          costs anything, and it is the one guarded by both a distance and a
 *          time window.
 *   COMMIT / CANCEL  a momentary answer on the release.
 */
#include "gesture.h"
#include "lumilang_imath.h"

#include <stddef.h>

/* Millimetres to device pixels at this panel's density, rounded to nearest -
 * the same conversion lumilang.c does, and rounded for the same reason: 4 mm at
 * 167 dpi is 26.3 px and truncation would make every threshold slightly
 * tighter than the one that was written down. */
static int32_t millimetres_to_pixels(double dpi, double millimetres)
{
    return (int32_t) ((millimetres * dpi / 25.4) + 0.5);
}

static double density(double dpi)
{
    return dpi > 0 ? dpi : 150;   /* lumilang.c's stated default */
}

static gesture_reach_t reach_at(double dpi)
{
    return (gesture_reach_t) {millimetres_to_pixels(dpi, GEST_STRIP_MM), millimetres_to_pixels(dpi, GEST_CLAIM_MM), millimetres_to_pixels(dpi, GEST_COMMIT_MM),
                           millimetres_to_pixels(dpi, GEST_CANCEL_MM), millimetres_to_pixels(dpi, GEST_FLING_MM_S)};
}

const gesture_reach_t *gesture_edge_reach(const gest_t *gesture, gest_edge_t edge)
{
    return &gesture->reach[edge == GEST_EDGE_LEFT || edge == GEST_EDGE_RIGHT ? GESTURE_AXIS_X : GESTURE_AXIS_Y];
}

static int32_t iabs(int32_t v)
{
    return v < 0 ? -v : v;
}

void gest_init(gest_t *g, const gest_panel_t *panel)
{
    /* Zero first: this is the only place the live stroke state is cleared, so
     * a re-init between strokes is a clean start rather than a half one. */
    gest_t z = {0};
    *g = z;
    g->panel = *panel;

    g->reach[GESTURE_AXIS_X] = reach_at(density(panel->dpi_x));
    g->reach[GESTURE_AXIS_Y] = reach_at(density(panel->dpi_y));

    /* A strip may never be so wide that it is most of the panel. On a very
     * small or very dense display 4 mm can be a third of the width, and a
     * third of the panel that an app cannot drag in is not a gesture strip,
     * it is a broken screen. An eighth of the short axis is the cap. */
    int32_t shortest = panel->w < panel->h ? panel->w : panel->h;
    int32_t cap = shortest / 8;
    for (int axis = GESTURE_AXIS_X; axis <= GESTURE_AXIS_Y; axis++) {
        int32_t *strip = &g->reach[axis].strip_px;
        if (cap > 0 && *strip > cap) {
            *strip = cap;
        }
        if (*strip < 1) {
            *strip = 1;
        }
    }
}

gest_action_t gest_edge_action(gest_edge_t e)
{
    switch (e) {
    case GEST_EDGE_LEFT:
    case GEST_EDGE_RIGHT:  return GEST_BACK;
    case GEST_EDGE_BOTTOM: return GEST_HOME;
    case GEST_EDGE_TOP:    return GEST_SETTINGS;
    default:               return GEST_NONE;
    }
}

/* @req UI-5 */
bool gest_scroll_allowed(const gest_t *g, int32_t x, int32_t y)
{
    return gest_edge_at(g, x, y) != GEST_EDGE_BOTTOM;
}

gest_edge_t gest_edge_at(const gest_t *g, int32_t x, int32_t y)
{
    int32_t w = g->panel.w, h = g->panel.h;
    if (x < 0 || y < 0 || x >= w || y >= h) {
        return GEST_EDGE_NONE;
    }

    if (g->panel.round) {
        /* A round panel is not a small rectangle, and its strips are not
         * rectangles either. TOUCH.md rule 13 says the usable content area is
         * the inscribed square - about 70% of the diameter - so everything
         * between that square and the rim is space no document could have put
         * a control in. The strips live there and cost the app nothing at all,
         * which is the one respect in which a round panel has it easier.
         *
         * Which strip is decided by 90-degree sector rather than by which
         * rectangle a point falls in: |dx| >= |dy| is exactly the left and
         * right quadrants, and the remainder is top and bottom. */
        int32_t cx = w / 2, cy = h / 2;
        int32_t R  = (w < h ? w : h) / 2;
        int32_t dx = x - cx, dy = y - cy;
        int64_t r2 = (int64_t) dx * dx + (int64_t) dy * dy;

        if (r2 > (int64_t) R * R) {
            return GEST_EDGE_NONE;              /* not on the glass */
        }
        /* 0.707 R is the inscribed square's corner, and everything outside it
         * is strip. There is no "but never thinner than the flat strip" guard
         * here, and there was one until a mutation run showed it could not
         * fire: gest_init caps strip_px at an eighth of the short axis, which
         * on a round panel is R/4, and the annulus is always R - 0.707R =
         * 0.293R. A quarter is less than 0.293, so the annulus is wider than
         * the rectangular strip on every round panel there can be. The
         * invariant is asserted in panel/test/test_gesture.c rather than
         * defended by a branch nothing can reach. */
        int32_t inner = (int32_t) ((int64_t) R * 707 / 1000);
        if (r2 < (int64_t) inner * inner) {
            return GEST_EDGE_NONE;
        }
        if (iabs(dx) >= iabs(dy)) {
            return dx < 0 ? GEST_EDGE_LEFT : GEST_EDGE_RIGHT;
        }
        return dy < 0 ? GEST_EDGE_TOP : GEST_EDGE_BOTTOM;
    }

    /* Rectangular: the nearest edge in strips (millimetres where the axes differ) wins, so a corner means what a person
     * can predict; a tie goes to back, the gesture that costs least when it fires by accident. */
    static const gest_edge_t EDGES[4] = {GEST_EDGE_LEFT, GEST_EDGE_RIGHT, GEST_EDGE_TOP, GEST_EDGE_BOTTOM};
    const int32_t distance[4] = {x, w - 1 - x, y, h - 1 - y};
    gest_edge_t nearest = GEST_EDGE_NONE;
    int64_t nearest_distance = 0, nearest_strip = 1;
    for (int side = 0; side < 4; side++) {
        int32_t strip = gesture_edge_reach(g, EDGES[side])->strip_px;
        if (distance[side] < strip &&
            (nearest == GEST_EDGE_NONE || (int64_t) distance[side] * nearest_strip < nearest_distance * strip)) {
            nearest = EDGES[side];
            nearest_distance = distance[side];
            nearest_strip = strip;
        }
    }
    return nearest;
}

/* Travel perpendicular to the edge, positive inward. */
static int32_t inward(gest_edge_t e, int32_t dx, int32_t dy)
{
    switch (e) {
    case GEST_EDGE_LEFT:   return  dx;
    case GEST_EDGE_RIGHT:  return -dx;
    case GEST_EDGE_TOP:    return  dy;
    case GEST_EDGE_BOTTOM: return -dy;
    default:               return 0;
    }
}

/* Travel along the edge, unsigned. */
static int32_t along(gest_edge_t e, int32_t dx, int32_t dy)
{
    switch (e) {
    case GEST_EDGE_LEFT:
    case GEST_EDGE_RIGHT:  return iabs(dy);
    default:               return iabs(dx);
    }
}

gest_action_t gest_action(const gest_t *g)
{
    return g->phase == GEST_PHASE_COMMIT ? gest_edge_action(g->edge) : GEST_NONE;
}

/* @req UI-53 */
const char *gest_swipe_dir(const gest_t *g)
{
    static const char *const travel[GEST_EDGE_BOTTOM + 1] = {
        [GEST_EDGE_LEFT] = "right", [GEST_EDGE_RIGHT] = "left",
        [GEST_EDGE_BOTTOM] = "up",
    };
    bool commit = g->phase == GEST_PHASE_COMMIT && g->edge <= GEST_EDGE_BOTTOM;
    return commit ? travel[g->edge] : NULL;
}

int gest_progress(const gest_t *g)
{
    if (g->phase != GEST_PHASE_DRAG && g->phase != GEST_PHASE_COMMIT) {
        return 0;
    }
    int32_t commit = gesture_edge_reach(g, g->edge)->commit_px;
    if (commit <= 0) {
        return 0;
    }
    int32_t t = g->travel;
    if (t < 0) t = 0;
    long thousandths = (long) t * 1000 / commit;
    return thousandths > 1000 ? 1000 : (int) thousandths;
}

bool gest_will_commit(const gest_t *g)
{
    return g->phase == GEST_PHASE_DRAG && g->travel >= gesture_edge_reach(g, g->edge)->commit_px;
}

/* ------------------------------------------------------------- the velocity
 *
 * A ring of the last GEST_VEL_HIST samples. gesture.h says why this is a
 * history and not the single lagging sample it replaced; the short version is
 * that a window shorter than the sample period is not a window.
 */
static void vel_push(gest_t *g, int32_t travel, uint32_t ms)
{
    g->hist_travel[g->hist_head] = travel;
    g->hist_ms[g->hist_head]     = ms;
    g->hist_head = (uint8_t) ((g->hist_head + 1) % GEST_VEL_HIST);
    if (g->hist_n < GEST_VEL_HIST) {
        g->hist_n++;
    }
}

/* Speed in px/s from `ms`/`travel` back to the oldest sample still inside
 * GEST_VEL_MS - or to the oldest sample there is, when the history does not
 * span the window. `*span` reports which it was, in ms, so a caller (and a
 * test) can tell a measurement over 60 ms from one over 12.
 *
 * Reaching for the *oldest* rather than the newest sample in the window is
 * the deliberate half. The newest is one sample away and reproduces exactly
 * the defect this replaced; the oldest gives the longest baseline the window
 * allows, which is what makes the answer a speed rather than a difference. */
static long vel_speed(const gest_t *g, int32_t travel, uint32_t ms,
                      uint32_t *span)
{
    int32_t  ref_travel = travel;
    uint32_t ref_ms     = ms;
    bool     found      = false;

    /* Walk oldest to newest and stop at the first sample inside the window.
     * `hist_n` may be short of the ring, so start from the oldest slot the
     * ring actually holds. */
    for (uint8_t i = 0; i < g->hist_n; i++) {
        uint8_t slot = (uint8_t) ((g->hist_head + GEST_VEL_HIST - g->hist_n + i)
                                  % GEST_VEL_HIST);
        uint32_t age = ms - g->hist_ms[slot];
        if (age <= GEST_VEL_MS) {
            ref_travel = g->hist_travel[slot];
            ref_ms     = g->hist_ms[slot];
            found      = true;
            break;
        }
    }
    if (!found && g->hist_n) {
        /* Everything is older than the window, which means the samples are
         * further apart than GEST_VEL_MS - the case the old code turned into
         * a one-sample difference. Use the newest of them: it is the closest
         * thing to the window there is, and its span is reported so nobody
         * has to guess. */
        uint8_t slot = (uint8_t) ((g->hist_head + GEST_VEL_HIST - 1) % GEST_VEL_HIST);
        ref_travel = g->hist_travel[slot];
        ref_ms     = g->hist_ms[slot];
    }

    uint32_t dt = ms - ref_ms;
    if (span) {
        *span = dt;
    }
    if (dt == 0) {
        return 0;
    }
    return (long) (travel - ref_travel) * 1000 / (long) dt;
}

/* ---------------------------------------------------------- the handle ---- */

void gest_dir(const gest_t *g, int32_t *dx, int32_t *dy)
{
    int32_t ox = 0, oy = 0;
    if (g->down && g->edge != GEST_EDGE_NONE) {
        if (g->panel.round) {
            /* The arc normal: inward along the radius through the origin.
             * Scaled to 1000 with an integer square root, so this stays a
             * pure function with no libm behind it. */
            int32_t cx = g->panel.w / 2, cy = g->panel.h / 2;
            int32_t vx = cx - g->sx, vy = cy - g->sy;
            int64_t r = lumim_isqrt((uint32_t) ((int64_t) vx * vx + (int64_t) vy * vy));   /* < 2^32 on any panel here */
            if (r > 0) {
                ox = (int32_t) ((int64_t) vx * 1000 / r);
                oy = (int32_t) ((int64_t) vy * 1000 / r);
            }
        } else {
            switch (g->edge) {
            case GEST_EDGE_LEFT:   ox =  1000; break;
            case GEST_EDGE_RIGHT:  ox = -1000; break;
            case GEST_EDGE_TOP:    oy =  1000; break;
            case GEST_EDGE_BOTTOM: oy = -1000; break;
            default: break;
            }
        }
    }
    if (dx) *dx = ox;
    if (dy) *dy = oy;
}

bool gest_handle_visible(const gest_t *g)
{
    if (g->phase == GEST_PHASE_DRAG) {
        return true;
    }
    /* WATCH, and only once the finger has actually moved: a tap in a strip
     * produces no travel and must stay invisible. gesture.h says why this is
     * movement rather than the press itself. */
    return g->phase == GEST_PHASE_WATCH && g->travel != 0;
}

gest_phase_t gest_feed(gest_t *g, int32_t x, int32_t y, bool pressed,
                       uint32_t ms, bool excluded)
{
    /* ---- release ---- */
    if (!pressed) {
        if (g->phase == GEST_PHASE_DRAG) {
            int32_t travel = inward(g->edge, x - g->sx, y - g->sy);
            /* px per second over a real GEST_VEL_MS of history, not the gap to the previous sample. An unmoved or
             * zero-duration sample is not a fling, which is the safe way for this to be wrong. */
            uint32_t dt = 0;
            long speed = vel_speed(g, travel, ms, &dt);
            g->last_speed = (int32_t) speed;
            g->last_speed_ms = dt;

            g->travel = travel;
            const gesture_reach_t *reach = gesture_edge_reach(g, g->edge);
            if (travel >= reach->commit_px) {
                g->phase = GEST_PHASE_COMMIT;        /* far enough, whatever the speed */
            } else if (travel >= reach->cancel_px && speed >= reach->fling_px_s) {
                /* Short, but thrown rather than placed. The floor matters as
                 * much as the speed does: a 3 mm twitch can easily be moving
                 * at 1000 px/s, and firing back on it would make the edges of
                 * the panel feel haunted. */
                g->phase = GEST_PHASE_COMMIT;
            } else {
                /* Everything else, which includes the important one: dragged
                 * out past the commit line, seen the overlay, and pulled back.
                 * That reads as no and it is treated as no. */
                g->phase = GEST_PHASE_CANCEL;
            }
        } else {
            g->phase = GEST_PHASE_IDLE;
        }
        g->down = false;
        return g->phase;
    }

    /* ---- the press sample ---- */
    if (!g->down) {
        g->down   = true;
        g->sx     = x;
        g->sy     = y;
        g->st     = ms;
        g->travel = 0;
        g->hist_head = 0;
        g->hist_n    = 0;
        g->last_speed = 0;
        g->last_speed_ms = 0;
        vel_push(g, 0, ms);
        g->edge   = gest_edge_at(g, x, y);
        /* The bound on exclusion, and it is deliberately here rather than in
         * the caller: an app may claim back the side strips (back has the
         * double-gesture fallback) and the bottom one (home stays in the
         * settings sheet), over its own rectangle. Never the top: settings is
         * the escape that is always there. @req UI-57 */
        if (excluded && g->edge != GEST_EDGE_TOP) {
            g->edge = GEST_EDGE_NONE;
        }
        g->phase = (g->edge == GEST_EDGE_NONE) ? GEST_PHASE_IDLE : GEST_PHASE_WATCH;
        return g->phase;
    }

    /* ---- a move while held ---- */
    if (g->phase != GEST_PHASE_WATCH && g->phase != GEST_PHASE_DRAG) {
        return g->phase;             /* this stroke was already decided against */
    }

    int32_t dx = x - g->sx, dy = y - g->sy;
    int32_t t  = inward(g->edge, dx, dy);
    g->travel  = t;
    vel_push(g, t, ms);

    if (g->phase == GEST_PHASE_WATCH) {
        if (ms - g->st > GEST_CLAIM_MS) {
            /* Too slow to be a swipe in from the bezel. Give the stroke up
             * for good - not back to WATCH on the next sample - so that a slow
             * drag which happens to cross the threshold later is never taken
             * out from under the app halfway through. */
            g->phase = GEST_PHASE_IDLE;
            return g->phase;
        }
        if (t < gesture_edge_reach(g, g->edge)->claim_px) {
            return g->phase;
        }
        /* One more condition than the distance, and it is the one that stops
         * this eating an app's scrolling: the movement has to be mostly
         * inward. A finger that started in the left strip and went 30 px down
         * and 27 px right is scrolling a list, not swiping back. A 45-degree
         * cone is the cheapest statement of "mostly". */
        if (along(g->edge, dx, dy) > t) {
            return g->phase;
        }
        g->phase = GEST_PHASE_DRAG;
    }
    return g->phase;
}

/* ------------------------------------------------------- the display timeout
 *
 * @req UI-13
 *
 * gesture.h states the rule; this is it as a state machine, and it is short
 * enough to read in one sitting on purpose. Everything that makes the timeout
 * hard - what "off" costs this particular panel, which timer to pause, what
 * NVS said - is in the wiring, because none of it changes what the machine
 * decides.
 */

void wake_init(wake_t *w, uint32_t dim_ms, uint32_t off_ms, uint32_t ms)
{
    wake_t z = {0};
    *w = z;
    w->dim_ms  = dim_ms;
    w->off_ms  = off_ms;
    w->state   = PANEL_PRESENT_ACTIVE;
    w->seen_ms = ms;
}

panel_present_t wake_tick(wake_t *w, uint32_t ms)
{
    /* A finger on the glass is a person at the panel. Nothing times out under
     * one, which matters for the long press an app may be receiving: a panel
     * that went dark half-way through somebody holding a button would be
     * measuring the wrong thing entirely. */
    if (w->down) {
        w->seen_ms = ms;
    }

    /* Unsigned, so this is still the elapsed time across the 49-day wrap of a
     * millisecond clock. */
    uint32_t idle = ms - w->seen_ms;

    /* Off first: where the two timers overlap the panel is off, not dim.
     * Deriving the state from one elapsed time rather than stepping through
     * the states means there is no ratchet to get stuck in - a panel that was
     * off is active again the moment something is seen, without a path
     * through dim on the way back. */
    if (w->off_ms && idle >= w->off_ms) {
        w->state = PANEL_PRESENT_OFF;
    } else if (w->dim_ms && idle >= w->dim_ms) {
        w->state = PANEL_PRESENT_DIM;
    } else {
        w->state = PANEL_PRESENT_ACTIVE;
    }
    return w->state;
}

bool wake_input(wake_t *w, bool pressed, uint32_t ms)
{
    if (pressed && !w->down) {
        /* The press sample, and the only place a stroke is condemned. Whether
         * it is depends on what the panel was showing at the instant it
         * arrived: a person aiming at something they could see is aiming at
         * something, and a person touching a panel that is off is not. */
        w->down    = true;
        w->seen_ms = ms;
        if (w->state == PANEL_PRESENT_OFF) {
            w->eating = true;
        }
        w->state = PANEL_PRESENT_ACTIVE;
        return !w->eating;
    }
    if (pressed) {
        w->seen_ms = ms;
        return !w->eating;
    }

    /* The release. It is the last sample of the stroke, so it is the last one
     * swallowed - this is the half that a naive "swallow the press" drops,
     * and dropping it is how a button fires on lift from a panel that was
     * asleep. The stroke ends here and the next one starts clean. */
    bool deliver = !w->eating;
    if (w->down) {
        w->seen_ms = ms;               /* letting go is the last thing seen */
    }
    w->down   = false;
    w->eating = false;
    return deliver;
}

panel_present_t wake_state(const wake_t *w)
{
    return w->state;
}

bool wake_eating(const wake_t *w)
{
    return w->eating;
}

const char *wake_present_name(panel_present_t p)
{
    switch (p) {
    case PANEL_PRESENT_DIM: return "dim";
    case PANEL_PRESENT_OFF: return "off";
    default:                return "active";
    }
}

bool wake_key(wake_t *w, uint32_t ms)
{
    bool asleep = w->state == PANEL_PRESENT_OFF;
    w->state = PANEL_PRESENT_ACTIVE;
    w->seen_ms = ms;
    return !asleep;
}

void gkey_init(gkey_t *k, uint32_t ms)
{
    *k = (gkey_t) {.edge_ms = ms};
}

gkey_event_t gkey_feed(gkey_t *k, bool down, uint32_t ms)
{
    if (down != k->raw) {
        k->raw = down;
        k->edge_ms = ms;
        return GKEY_NONE;
    }
    if (ms - k->edge_ms < GKEY_DEBOUNCE_MS) {
        return GKEY_NONE;
    }
    if (!k->armed) {
        k->armed = !down;
        return GKEY_NONE;
    }
    if (down && !k->held) {
        k->held = true;
        k->fired = false;
        k->down_ms = k->edge_ms;
        return GKEY_DOWN;
    }
    if (down && !k->fired && ms - k->down_ms >= GKEY_LONG_MS) {
        k->fired = true;
        return GKEY_LONG;
    }
    if (!down && k->held) {
        k->held = false;
        return k->fired ? GKEY_NONE : GKEY_SHORT;
    }
    return GKEY_NONE;
}

/* ------------------------------------------------------ the page drag (UI-98) */

void gest_pan_init(gest_pan_t *p, const gest_panel_t *panel)
{
    gest_pan_t z = {0};
    *p = z;
    gesture_reach_t across = reach_at(density(panel->dpi_x));
    p->claim_px   = across.claim_px;
    p->cancel_px  = across.cancel_px;
    p->fling_px_s = across.fling_px_s;
    p->claim_y_px = reach_at(density(panel->dpi_y)).claim_px;
    p->turn_px    = panel->w * GEST_PAN_TURN_PER_MILLE / 1000;
}

void gest_turn(gest_t *gesture, gest_pan_t *pan)
{
    gest_panel_t turned = { .w = gesture->panel.h, .h = gesture->panel.w, .dpi_x = gesture->panel.dpi_y, .dpi_y = gesture->panel.dpi_x, .round = gesture->panel.round };
    gest_init(gesture, &turned);
    gest_pan_init(pan, &turned);
}

static void pan_hist(gest_pan_t *p, int32_t dx, uint32_t ms)
{
    p->hist_dx[p->hist_head] = dx;
    p->hist_ms[p->hist_head] = ms;
    p->hist_head = (uint8_t) ((p->hist_head + 1) % GEST_VEL_HIST);
    if (p->hist_n < GEST_VEL_HIST) {
        p->hist_n++;
    }
}

/* The release: a turn past turn_px, or thrown past cancel_px at fling speed (over GEST_VEL_MS, as gest_feed). */
static gest_phase_t pan_release(gest_pan_t *p, int32_t x, uint32_t ms)
{
    int32_t dx = x - p->sx;
    int i = (p->hist_head + GEST_VEL_HIST - p->hist_n) % GEST_VEL_HIST;
    for (int k = 0; k < p->hist_n - 1 && ms - p->hist_ms[i] > GEST_VEL_MS; k++) {
        i = (i + 1) % GEST_VEL_HIST;
    }
    uint32_t dt = ms - p->hist_ms[i];
    int32_t moved = dx - p->hist_dx[i];
    int32_t speed = dt ? (int32_t) ((int64_t) iabs(moved) * 1000 / dt) : 0;
    bool thrown = iabs(dx) >= p->cancel_px && speed >= p->fling_px_s && moved != 0 && (moved < 0) == (dx < 0);
    p->dx = dx;
    return (iabs(dx) >= p->turn_px || thrown) ? GEST_PHASE_COMMIT : GEST_PHASE_CANCEL;
}

static gest_phase_t pan_press(gest_pan_t *p, int32_t x, int32_t y, uint32_t ms, bool owned)
{
    p->down = true;
    p->sx = x;
    p->sy = y;
    p->st = ms;
    p->dx = 0;
    p->hist_head = p->hist_n = 0;
    pan_hist(p, 0, ms);
    return p->phase = owned ? GEST_PHASE_IDLE : GEST_PHASE_WATCH;
}

/* WATCH to DRAG: 4 mm mostly sideways inside the claim window; slow or vertical goes back to the document. */
static gest_phase_t pan_claim(gest_pan_t *p, int32_t dx, int32_t dy, uint32_t ms)
{
    if (ms - p->st > GEST_CLAIM_MS || (iabs(dy) > iabs(dx) && iabs(dy) >= p->claim_y_px)) {
        return GEST_PHASE_IDLE;
    }
    return iabs(dx) >= p->claim_px && iabs(dy) <= iabs(dx) ? GEST_PHASE_DRAG : GEST_PHASE_WATCH;
}

gest_phase_t gest_pan_feed(gest_pan_t *p, int32_t x, int32_t y, bool pressed,
                           uint32_t ms, bool owned)
{
    if (!pressed) {
        p->phase = p->down && p->phase == GEST_PHASE_DRAG ? pan_release(p, x, ms) : GEST_PHASE_IDLE;
        p->down = false;
        return p->phase;
    }
    if (!p->down) {
        return pan_press(p, x, y, ms, owned);
    }
    if (p->phase != GEST_PHASE_WATCH && p->phase != GEST_PHASE_DRAG) {
        return p->phase;
    }
    int32_t dx = x - p->sx, dy = y - p->sy;
    pan_hist(p, dx, ms);
    if (p->phase == GEST_PHASE_WATCH) {
        p->phase = pan_claim(p, dx, dy, ms);
    }
    if (p->phase == GEST_PHASE_DRAG) {
        p->dx = dx;
    }
    return p->phase;
}

int gest_pan_step(const gest_pan_t *p)
{
    return p->phase == GEST_PHASE_COMMIT ? (p->dx < 0 ? 1 : -1) : 0;
}
