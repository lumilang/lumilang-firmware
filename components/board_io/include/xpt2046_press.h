/* @req HW-277. When an XPT2046 is pressed: the one rule of the panel and the probe, sample by sample.
 * z = Z1 + 4095 - Z2 is no pressure but 4095 * path / (path + contact), path ~ X + 4095 - Y (ADS7846 datasheet, table II): a
 * limit on z alone wants a contact six times as good where path is short. So the contact itself is limited, in units of both
 * plates in series, and z only has to stand over the noise at rest. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The figures a recording from a real panel may move (panel/test/test_xpt2046_press.c reads one and says which). */
#define XPT2046_STRONG 400          /* z that was always a press; still is, at once, whatever the contact works out to */
#define XPT2046_FLOOR_MIN 60        /* z under this is never a press, however quiet the panel */
#define XPT2046_NOISE_SPREADS 8     /* the floor stands this many mean deviations over the level at rest */
#define XPT2046_CONTACT_MOST 9      /* contact in halves of both plates in series: a press at or under this, what z >= 400 asks in the middle... */
#define XPT2046_CONTACT_HELD 18     /* ...held up to this */
#define XPT2046_RAIL 50             /* X or Y this close to either end is an open plate, not a finger */
#define XPT2046_WEAK_MOST 8         /* samples a press outlives while none is good: a stuck level never holds it */
#define XPT2046_LIFT_SAMPLES 5      /* samples with nothing there before a press ends, 50 ms at the panel's 10 ms: a sliding finger
                                     * that loses contact for up to 40 ms (Android's least gap between two taps) stays one drag */

typedef enum {
    XPT2046_UP = 0,
    XPT2046_WEAK,    /* still down, too light to say where: the last point stands */
    XPT2046_DOWN,    /* down, and X and Y are good */
} xpt2046_touch_t;

/* All zeros to begin. level and spread are z at rest and its mean deviation, times 16. */
typedef struct {
    int32_t level, spread;
    uint8_t rested, agreeing, weak, gone;
    bool down;
} xpt2046_rule_t;

/* The least z that can be a press on this panel: over its noise at rest, never above what always was one. */
static inline int xpt2046_floor(const xpt2046_rule_t *press)
{
    int floor = (press->level + XPT2046_NOISE_SPREADS * press->spread) / 16;
    return floor < XPT2046_FLOOR_MIN ? XPT2046_FLOOR_MIN : floor > XPT2046_STRONG ? XPT2046_STRONG : floor;
}

static inline bool xpt2046_on_glass(int x, int y)
{
    return x >= XPT2046_RAIL && x <= 4095 - XPT2046_RAIL && y >= XPT2046_RAIL && y <= 4095 - XPT2046_RAIL;
}

/* contact <= most halves of both plates in series, the two plates taken as equal. */
static inline bool xpt2046_contact_within(int z, int x, int y, int most)
{
    return (x + 4095 - y) * (4095 - z) <= 4095 * most * z;
}

/* A sample taken while nothing touches: what this panel's noise is. */
static inline void xpt2046_rest(xpt2046_rule_t *press, int z)
{
    int off;
    z = z < 0 ? 0 : z > XPT2046_STRONG ? XPT2046_STRONG : z;
    if (!press->rested) {
        press->level = z * 16;
        press->spread = 0;
        press->rested = 1;
        return;
    }
    off = z * 16 - press->level;
    press->level += off / 16;
    press->spread += ((off < 0 ? -off : off) - press->spread) / 16;
}

/* Z1 and Z2 as one level: about 0 untouched. */
static inline int xpt2046_level(int z1, int z2)
{
    return z1 + 4095 - z2;
}

/* What the pointer is told of a sample: nothing while nothing is there, and a release dated as of the second such sample rather
 * than the last (10 ms a sample), or the wait would read as a finger that stopped and a flick would be lost. `told_ms` is when
 * it was last told anything. */
static inline bool xpt2046_told(bool down, bool lost, uint32_t told_ms, uint32_t *ms)
{
    uint32_t waited = (XPT2046_LIFT_SAMPLES - 2) * 10;
    if (!down && *ms - told_ms > waited) {
        *ms -= waited;
    }
    return !down || !lost;
}

/* One sample, 12-bit counts. A strong one is a press at once; a light one when the next agrees. */
static inline xpt2046_touch_t xpt2046_press(xpt2046_rule_t *press, int z, int x, int y)
{
    int floor = xpt2046_floor(press);
    bool glass = xpt2046_on_glass(x, y);
    bool strong = glass && z >= XPT2046_STRONG;
    bool good = strong || (glass && z >= floor && xpt2046_contact_within(z, x, y, XPT2046_CONTACT_MOST));
    if (good) {
        press->agreeing += press->agreeing < 2;
        press->weak = press->gone = 0;
        press->down = press->down || strong || press->agreeing == 2;
        return press->down ? XPT2046_DOWN : XPT2046_UP;
    }
    press->agreeing = 0;
    if (press->down && press->weak < XPT2046_WEAK_MOST) {
        bool held = glass && z * 4 >= floor * 3 && xpt2046_contact_within(z, x, y, XPT2046_CONTACT_HELD);
        press->gone = held ? 0 : (uint8_t) (press->gone + 1);
        if (press->gone < XPT2046_LIFT_SAMPLES) {
            press->weak++;   /* a few lost samples never end a press */
            return XPT2046_WEAK;
        }
    }
    press->down = false;
    press->weak = press->gone = 0;
    xpt2046_rest(press, z);
    return XPT2046_UP;
}
