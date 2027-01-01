#pragma once
/* @req HW-42 @req UI-100
 *
 * A rotary encoder's two contacts read into clicks: a pure function, no GPIO, so panel/test/test_knob.inc feeds it recorded
 * edges. Every change of either contact comes here. A bounce steps forth and back and cancels itself, so there is no wait
 * and no timer; a click counts when the contacts are back where a click ends, whatever was missed on the way.
 */
#include <stdbool.h>
#include <stdint.h>

/* Whether the image carries the knob: left out of an image class none of whose boards has one (PANEL_KNOB). @req HW-42 */
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && !CONFIG_PANEL_KNOB
#define BOARD_KNOB 0
#else
#define BOARD_KNOB 1
#endif

#define KNOB_EDGES_DEFAULT 4   /* most encoders close and open both contacts once a click */

typedef struct {
    uint8_t levels;   /* the contacts at the last edge: a is bit 1, b is bit 0 */
    uint8_t edges;    /* changes per click: 4, 2 or 1 */
    int8_t  moved;    /* changes since the last click's end, clockwise above 0 */
} knob_t;

/* Whether `edges` is a count a click can have. */
static inline bool knob_edges_ok(int edges) { return edges == 1 || edges == 2 || edges == 4; }

static inline void knob_start(knob_t *knob, int edges, unsigned levels)
{
    *knob = (knob_t) {.levels = (uint8_t) levels, .edges = (uint8_t) (knob_edges_ok(edges) ? edges : KNOB_EDGES_DEFAULT)};
}

/* The contacts read `levels`: the clicks that ended with it, clockwise (a falls or rises before b) above 0. */
int knob_edge(knob_t *knob, unsigned levels);
