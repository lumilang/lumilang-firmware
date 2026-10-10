/* @req HW-46. Which e-paper driver a board runs when its file declares a tri-colour variant beside the proven one:
 * the verb's decision and the strike rule, free of NVS so a host test reaches both. */
#pragma once
#include <stdbool.h>
#include <string.h>
#include <strings.h>

#define EPD_VARIANT_STRIKES 3   /* colour refreshes in a row that left BUSY set */

typedef enum { EPDV_REPORT, EPDV_PROVEN, EPDV_TRI, EPDV_UNKNOWN, EPDV_UNDECLARED } epdv_t;

/* What `EPDVARIANT <arg>` asks for. Colour is refused on a board whose file declares no variant. */
static inline epdv_t epd_variant_parse(const char *arg, bool declared)
{
    if (!arg || !*arg)
        return EPDV_REPORT;
    if (!strcasecmp(arg, "proven"))
        return EPDV_PROVEN;
    if (strcasecmp(arg, "tricolour"))
        return EPDV_UNKNOWN;
    return declared ? EPDV_TRI : EPDV_UNDECLARED;
}

/* The strike count after a colour refresh: any completed one clears it. */
static inline int epd_variant_strike(int strikes, bool completed)
{
    return completed ? 0 : strikes + 1;
}
