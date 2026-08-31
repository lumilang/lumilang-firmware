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
