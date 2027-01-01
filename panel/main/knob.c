/* @req HW-42 @req UI-100 */
#include "knob.h"

/* Where the contacts stand in the turn: a leads b clockwise, so 00, 10, 11, 01 are a quarter cycle apart. */
static const uint8_t QUARTER[4] = {0, 3, 1, 2};

int knob_edge(knob_t *knob, unsigned levels, bool quiet)
{
    unsigned closed = knob->levels & ~levels;
    if (!knob->edges) {
        knob->levels = (uint8_t) levels;
        return quiet ? (int) (closed >> 1) - (int) (closed & 1u) : 0;
    }
    unsigned turned = (QUARTER[levels & 3u] - QUARTER[knob->levels]) & 3u;
    knob->levels = (uint8_t) (levels & 3u);
    knob->moved = (int8_t) (knob->moved + (turned == 1 ? 1 : turned == 3 ? -1 : 0));   /* 2: a change was missed, its direction with it */
    bool ends = knob->edges == 4 ? levels == 3u : knob->edges == 1 || levels == 0u || levels == 3u;
    if (!ends) return 0;
    int half = knob->edges / 2, clicks = (knob->moved + (knob->moved < 0 ? -half : half)) / knob->edges;
    knob->moved = 0;
    return clicks;
}
