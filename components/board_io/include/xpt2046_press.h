/* @req HW-277. When an XPT2046 is pressed: the one rule the panel and the probe both follow, sample by sample.
 *
 * Pure integer arithmetic, so the host can test it (panel/test/test_xpt2046_press.c) and replay a recording through it.
 *
 * z = Z1 + 4095 - Z2 is no pressure. For Z1 and Z2 the controller drives Y+ and X- (ADS7846 datasheet, table II), so the
 * current runs through the Y plate from its top to the finger, the contact, and the X plate from the finger to its start:
 *     z = 4095 * path / (path + contact),   path ~ X + (4095 - Y).
 * One limit on z alone wants a contact about six times as good in the corner where path is short as in the one across. The rule therefore limits the contact
 * itself, in units of both plates in series, and keeps z only as a floor over this panel's own noise at rest. */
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

typedef enum {
    XPT2046_UP = 0,
    XPT2046_WEAK,    /* still down, too light to say where: the last point stands */
    XPT2046_DOWN,    /* down, and X and Y are good */
} xpt2046_touch_t;

/* All zeros to begin. level and spread are z at rest and its mean deviation, times 16. */
typedef struct {
    int32_t level, spread;
    uint8_t rested, agreeing, weak;
    bool down;
} xpt2046_press_t;

/* The least z that can be a press on this panel: over its noise at rest, never above what always was one. */
static inline int xpt2046_floor(const xpt2046_press_t *press)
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
static inline void xpt2046_rest(xpt2046_press_t *press, int z)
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

/* One sample, 12-bit counts. A strong one is a press at once; a light one when the next agrees. */
static inline xpt2046_touch_t xpt2046_press(xpt2046_press_t *press, int z, int x, int y)
{
    int floor = xpt2046_floor(press);
    bool glass = xpt2046_on_glass(x, y);
    bool strong = glass && z >= XPT2046_STRONG;
    bool good = strong || (glass && z >= floor && xpt2046_contact_within(z, x, y, XPT2046_CONTACT_MOST));
    if (good) {
        press->agreeing += press->agreeing < 2;
        press->weak = 0;
        press->down = press->down || strong || press->agreeing == 2;
        return press->down ? XPT2046_DOWN : XPT2046_UP;
    }
    press->agreeing = 0;
    if (press->down && press->weak < XPT2046_WEAK_MOST
        && (press->weak == 0 || (glass && z * 4 >= floor * 3 && xpt2046_contact_within(z, x, y, XPT2046_CONTACT_HELD)))) {
        press->weak++;   /* one bad sample never ends a press */
        return XPT2046_WEAK;
    }
    press->down = false;
    press->weak = 0;
    xpt2046_rest(press, z);
    return XPT2046_UP;
}
