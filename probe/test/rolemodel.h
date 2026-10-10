/* The calibrated per-role pin measurement model, shared by test_simulate.c
 * (scoring sweeps) and host/ (the backtest's electrical model). Moved here
 * from test_simulate.c unchanged; calibrate() there still holds it to the
 * readings below. @req HW-1 */
#pragma once

#include <stdbool.h>

/* ======================================================================
 * Part 1 - the measurement model
 *
 * Every entry is calibrated against a reading taken off real hardware, quoted
 * beside it. Where a role has no reading yet it says so, and the sweep's
 * result depends on it less for saying so.
 * ==================================================================== */

typedef enum {
    ROLE_BUS,           /* clock, data, WR, RD, DC - anything that swings */
    ROLE_CS,
    ROLE_RESET,
    ROLE_BACKLIGHT,         /* gate behind a pull-down: lifts partway */
    ROLE_BACKLIGHT_PINNED,  /* enable behind a stiff pull-down: does not lift */
    ROLE_UNCONNECTED,
    ROLE_DIVIDER,       /* battery sense and friends */
    ROLE_RAIL,
} role_t;

static void model_reads(role_t r, const char **state, int *mv, int *mv_up)
{
    switch (r) {
    case ROLE_BUS:
        /* MEASURED: 3.5" board, WR on 18 read analog/14; its data lines on
         * 15, 16, 13, 14 read analog/9, 9, 12, 9, all with mv_up near 2669.
         * A panel input is high impedance, so it damps rather than holds. */
        *state = "analog"; *mv = 12; *mv_up = 2669; return;
    case ROLE_CS:
        /* MEASURED: 2.4" board, CS on 27 read held_low/0 with mv_up 0 - an
         * internal pull-up could not lift it at all. */
        *state = "held_low"; *mv = 0; *mv_up = 0; return;
    case ROLE_RESET:
        /* MEASURED: 2.4" board, RST on 5 read held_high with no analogue
         * reading taken - GPIO5 has no ADC on a classic ESP32. */
        *state = "held_high"; *mv = -1; *mv_up = -1; return;
    case ROLE_BACKLIGHT:
        /* MEASURED: 2.4" board, backlight on 4 read analog/0, mv_up 1857. A
         * MOSFET gate behind a pull-down damps the pin to ground but does
         * lift under a pull-up, and this is the reading two versions of the
         * admission rule got wrong. */
        *state = "analog"; *mv = 0; *mv_up = 1857; return;
    case ROLE_BACKLIGHT_PINNED:
        /* MEASURED: 7.0" board, backlight on 2 read held_low/0 with mv_up 0
         * and mv_dn 0 - 100R into a boost converter's enable, and completely
         * indistinguishable from a grounded pin. This is the reading that
         * ended a hardware session: it was refused outright, nineteen other
         * pins were driven in both polarities, and the panel lit later when a
         * trial's own pin map drove GPIO2. */
        *state = "held_low"; *mv = 0; *mv_up = 0; return;
    case ROLE_DIVIDER:
        /* MEASURED: 2.4" board, 26 read analog/597 with mv_up 2152; 3.5"
         * board, 17 read active/490. Mid-rail, and not a control line. */
        *state = "analog"; *mv = 597; *mv_up = 2152; return;
    case ROLE_RAIL:
        /* MEASURED: 2.4" board, 25 read held_high/3100. */
        *state = "held_high"; *mv = 3100; *mv_up = 3100; return;
    case ROLE_UNCONNECTED:
    default:
        /* MEASURED: 2.4" board, 16 read free. */
        *state = "free"; *mv = -1; *mv_up = -1; return;
    }
}

/* The calibration set: every per-pin reading these two boards reported, with
 * the job that pin does according to the map that afterwards drew on it.
 * If the model above stops predicting these, it has been bent. */
struct calib { const char *board; int gpio; role_t role;
               const char *saw_state; int saw_mv, saw_mv_up; };

static const struct calib CALIBRATION[] = {
    /* 3.5" CrowPanel, ESP32-S3, identified as dlc35010r (i80-16). */
    {"3.5in", 18, ROLE_BUS,       "analog", 14, 2669},   /* WR */
    {"3.5in", 15, ROLE_BUS,       "analog",  9, 2669},   /* data */
    {"3.5in", 16, ROLE_BUS,       "analog",  9, 2669},   /* data */
    {"3.5in", 13, ROLE_BUS,       "analog", 12, 2669},   /* data */
    {"3.5in", 14, ROLE_BUS,       "analog",  9, 2669},   /* data */
    /* 2.4" board, classic ESP32, identified as tft_espi_setup22_ttgo_t4_v1_3. */
    {"2.4in",  4, ROLE_BACKLIGHT, "analog",  0, 1857},
    {"2.4in",  5, ROLE_RESET,     "held_high", -1, -1},
    {"2.4in", 27, ROLE_CS,        "held_low",  0, 0},
    {"2.4in", 16, ROLE_UNCONNECTED, "free",   -1, -1},
    {"2.4in", 25, ROLE_RAIL,      "held_high", 3100, 3100},
    {"2.4in", 26, ROLE_DIVIDER,   "analog",  597, 2152},
    /* 7.0" CrowPanel, ESP32-S3. GPIO 2 is its backlight - measured here by
     * driving it and watching the panel light, not read off a file - and it
     * is the reason this file now models two backlight circuits rather than
     * one. The reading stands on its own: it is what the pin did on the
     * bench, and it would still be that if no board file had ever existed. */
    {"7.0in",  2, ROLE_BACKLIGHT_PINNED, "held_low", 0, 0},
};
