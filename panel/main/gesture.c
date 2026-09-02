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

/* Millimetres to device pixels at this panel's density, rounded to nearest -
 * the same conversion lumilang.c does, and rounded for the same reason: 4 mm at
 * 167 dpi is 26.3 px and truncation would make every threshold slightly
 * tighter than the one that was written down. */
static int32_t mm_px(int dpi, double mm)
{
    return (int32_t) ((mm * dpi / 25.4) + 0.5);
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

    int dpi = panel->dpi > 0 ? panel->dpi : 150;   /* lumilang.c's stated default */
    g->strip_px  = mm_px(dpi, GEST_STRIP_MM);
    g->claim_px  = mm_px(dpi, GEST_CLAIM_MM);
    g->commit_px = mm_px(dpi, GEST_COMMIT_MM);
    g->cancel_px = mm_px(dpi, GEST_CANCEL_MM);
    g->fling_px_s = mm_px(dpi, GEST_FLING_MM_S);

    /* A strip may never be so wide that it is most of the panel. On a very
     * small or very dense display 4 mm can be a third of the width, and a
     * third of the panel that an app cannot drag in is not a gesture strip,
     * it is a broken screen. An eighth of the short axis is the cap. */
    int32_t shortest = panel->w < panel->h ? panel->w : panel->h;
    int32_t cap = shortest / 8;
    if (cap > 0 && g->strip_px > cap) {
        g->strip_px = cap;
    }
    if (g->strip_px < 1) {
        g->strip_px = 1;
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

    /* Rectangular: the nearest edge wins, rather than the first one tested.
     * The corners are the reason. A point at (0, 0) is inside both the left
     * strip and the top strip, and "whichever the code happened to check
     * first" is a rule nobody can predict from the outside - it would make the
     * top-left corner mean back and the top-right corner mean settings for no
     * reason a person could see. Nearest is at least a rule you can state. */
    int32_t dl = x, dr = w - 1 - x, dt = y, db = h - 1 - y;
    int32_t best = dl;
    if (dr < best) best = dr;
    if (dt < best) best = dt;
    if (db < best) best = db;
    if (best >= g->strip_px) {
        return GEST_EDGE_NONE;
    }
    /* Ties go to back. A corner is ambiguous by construction and back is the
     * gesture whose accidental firing costs least: it goes up one level, and
     * the level it came from is one gesture away. */
    if (best == dl) return GEST_EDGE_LEFT;
    if (best == dr) return GEST_EDGE_RIGHT;
    if (best == dt) return GEST_EDGE_TOP;
    return GEST_EDGE_BOTTOM;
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

int gest_progress(const gest_t *g)
{
    if (g->phase != GEST_PHASE_DRAG && g->phase != GEST_PHASE_COMMIT) {
        return 0;
    }
    if (g->commit_px <= 0) {
        return 0;
    }
    int32_t t = g->travel;
    if (t < 0) t = 0;
    long p = (long) t * 1000 / g->commit_px;
    return p > 1000 ? 1000 : (int) p;
}

bool gest_will_commit(const gest_t *g)
{
    return g->phase == GEST_PHASE_DRAG && g->travel >= g->commit_px;
}

gest_phase_t gest_feed(gest_t *g, int32_t x, int32_t y, bool pressed,
                       uint32_t ms, bool excluded)
{
    /* ---- release ---- */
    if (!pressed) {
        if (g->phase == GEST_PHASE_DRAG) {
            int32_t travel = inward(g->edge, x - g->sx, y - g->sy);
            uint32_t dt = ms - g->vel_ms;
            /* px per second over the velocity window. An unmoved or
             * zero-duration sample is not a fling, which is the safe way for
             * this to be wrong. */
            long speed = 0;
            if (dt > 0) {
                speed = (long) (travel - g->vel_travel) * 1000 / (long) dt;
            }

            g->travel = travel;
            if (travel >= g->commit_px) {
                g->phase = GEST_PHASE_COMMIT;        /* far enough, whatever the speed */
            } else if (travel >= g->cancel_px && speed >= g->fling_px_s) {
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
        g->vel_travel = 0;
        g->vel_ms = ms;
        g->edge   = gest_edge_at(g, x, y);
        /* The bound on exclusion, and it is deliberately here rather than in
         * the caller: an app may claim back the strips that carry `back`,
         * because back has the double-gesture fallback that reaches the
         * runtime whatever the app does. It may not claim back the strips that
         * carry `home` and `settings`. Those are the escapes. */
        if (excluded && (g->edge == GEST_EDGE_LEFT || g->edge == GEST_EDGE_RIGHT)) {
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
    if (ms - g->vel_ms >= GEST_VEL_MS) {
        g->vel_travel = t;
        g->vel_ms     = ms;
    }

    if (g->phase == GEST_PHASE_WATCH) {
        if (ms - g->st > GEST_CLAIM_MS) {
            /* Too slow to be a swipe in from the bezel. Give the stroke up
             * for good - not back to WATCH on the next sample - so that a slow
             * drag which happens to cross the threshold later is never taken
             * out from under the app halfway through. */
            g->phase = GEST_PHASE_IDLE;
            return g->phase;
        }
        if (t < g->claim_px) {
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
