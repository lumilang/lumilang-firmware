#include <string.h>
/* @req HW-4 */
#include "logic.h"

int pl_backlight_slot(pl_bus_t bus)
{
    /* Three buses, three layouts, and the backlight is last in each:
     *   i80  wr rd dc cs rst bl              -> 5
     *   spi  sck mosi miso cs dc rst bl      -> 6
     *   rgb  de vsync hsync pclk bl          -> 4
     * A constant here was wrong twice, in opposite directions. */
    switch (bus) {
        case PL_BUS_SPI: return 6;
        case PL_BUS_RGB: return 4;
        default:         return 5;
    }
}

int pl_bisect_mid(int lo, int hi)
{
    return lo + (hi - lo) / 2;
}

void pl_bisect_step(int lo, int hi, bool responded, int *new_lo, int *new_hi)
{
    int mid = pl_bisect_mid(lo, hi);
    if (responded) {
        *new_lo = lo;                       /* it is in the half we drove */
        *new_hi = mid;
    } else {
        *new_lo = mid;
        *new_hi = hi;
    }
}

const char *pl_json_escape(char *dst, size_t n, const char *src)
{
    size_t o = 0;
    if (n == 0) {
        return dst;
    }
    for (size_t i = 0; src && src[i] && o + 2 < n; i++) {
        if (src[i] == '"' || src[i] == '\\') {
            dst[o++] = '\\';
        } else if ((unsigned char) src[i] < 0x20) {
            continue;                       /* control chars have no place */
        }
        dst[o++] = src[i];
    }
    dst[o] = '\0';
    return dst;
}

bool pl_signals_degenerate(const signed char *sig, int n, int min_distinct)
{
    int distinct = 0;
    for (int k = 0; k < n; k++) {
        if (sig[k] < 0) {
            continue;
        }
        bool dup = false;
        for (int j = 0; j < k; j++) {
            dup |= (sig[j] == sig[k]);
        }
        if (!dup) {
            distinct++;
        }
    }
    return distinct < min_distinct;
}

void pl_bisect_begin(pl_bisect_t *b, int lo, int hi)
{
    b->lo = lo;
    b->hi = hi;
    b->tlo = b->thi = lo;
    b->nstack = 0;
    b->found = -1;
    b->asked = 0;
    b->exhausted = (hi - lo < 1);
}

bool pl_bisect_ask(pl_bisect_t *b, int *lo, int *hi)
{
    if (b->found >= 0 || b->exhausted) {
        return false;
    }
    /* A window of one still gets driven. That question is the whole defence
     * against a wrong answer earlier: a phantom narrows down to some single
     * pin, and only driving it alone shows that it was never the pin. */
    b->tlo = b->lo;
    b->thi = (b->hi - b->lo <= 1) ? b->hi : pl_bisect_mid(b->lo, b->hi);
    b->asked++;
    *lo = b->tlo;
    *hi = b->thi;
    return true;
}

void pl_bisect_say(pl_bisect_t *b, bool responded)
{
    if (b->found >= 0 || b->exhausted) {
        return;
    }
    if (b->hi - b->lo <= 1) {
        if (responded) {
            b->found = b->lo;
        } else if (b->nstack > 0) {
            b->nstack--;
            b->lo = b->slo[b->nstack];
            b->hi = b->shi[b->nstack];
        } else {
            b->exhausted = true;
        }
        return;
    }
    if (responded) {
        /* Keep the half this answer excluded, in case the answer was wrong. */
        if (b->nstack < PL_BISECT_DEPTH) {
            b->slo[b->nstack] = b->thi;
            b->shi[b->nstack] = b->hi;
            b->nstack++;
        }
        b->hi = b->thi;
    } else {
        b->lo = b->thi;
    }
}

int pl_bisect_result(const pl_bisect_t *b)
{
    return b->found;
}

bool pl_backlight_admits(const char *state, int mv)
{
    if (!state) {
        return false;
    }
    /* Something is driving it. Not ours to drive. */
    if (!strcmp(state, "active")) {
        return false;
    }
    /* A resistor divider parked between the rails. A backlight enable is not
     * one, and the boards that produced this rule have two of them. */
    if (mv > PL_DIVIDER_FLOOR_MV && mv < PL_DIVIDER_CEIL_MV) {
        return false;
    }
    /* A pin held hard at 3v3 that does not droop when pulled is a rail, not a
     * pull-up, and driving it low is a short. */
    if (!strcmp(state, "held_high") && mv >= PL_DIVIDER_CEIL_MV) {
        return false;
    }
    return true;
}
