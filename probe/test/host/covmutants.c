/* Answer-coverage mutants (issue 7): glass physics and board facts the wave-1
 * corpus never produces, each aimed at answers no wave-1 world state gives -
 * a BGR or inverted panel, a mirror, a gap, a clock out of range, a sync or
 * DE idle level, a lit rest state, an on-board LED. Run by `backtest
 * coverage` and by the findings that name them; wave1 and CI never see them.
 * Like mutants.c, each changes one value and says which. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backtest.h"
#include "board_profiles.h"
#include "tables.h"

/* The prior map and its board file, or false (why says so) when the truth
 * has no prior entry. */
static bool prior_pair(const truth_t *t, probe_candidate_t **c, probe_board_t **b,
                       char *why, size_t n)
{
    *c = mutant_prior(t);
    *b = sim_board(t->prior_id ? t->prior_id : t->id);
    if (!*c) {
        snprintf(why, n, "no prior entry carries this board's id");
    }
    return *c != NULL;
}

static bool lcd_ctrl(const truth_t *t, char *why, size_t n)
{
    if (t->epaper || (t->bus != BUS_SPI && t->bus != BUS_I80)) {
        snprintf(why, n, "not a spi/i80 lcd");
        return false;
    }
    return true;
}

static bool m_bgr(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!lcd_ctrl(t, why, n)) return false;
    t->panel_bgr = !t->panel_bgr;
    snprintf(why, n, "glass colour order %s (the prior says %s)",
             t->panel_bgr ? "BGR" : "RGB", t->panel_bgr ? "RGB" : "BGR");
    return true;
}

static bool m_invert(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!lcd_ctrl(t, why, n)) return false;
    t->panel_invert = !t->panel_invert;
    snprintf(why, n, "glass %s inversion", t->panel_invert ? "needs" : "must not have");
    return true;
}

static bool m_mirror(truth_t *t, int which, char *why, size_t n)
{
    if (t->epaper) {
        snprintf(why, n, "e-paper");
        return false;
    }
    if (which & 1) t->mirror_x = !t->mirror_x;
    if (which & 2) t->mirror_y = !t->mirror_y;
    snprintf(why, n, "glass mirrored in %s against the prior", which == 1 ? "x"
             : which == 2 ? "y" : "x and y");
    return true;
}

static bool m_swap_xy(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!lcd_ctrl(t, why, n)) return false;
    if (t->w == t->h) {
        snprintf(why, n, "square glass: a swap shows as a mirror");
        return false;
    }
    t->swap_xy = !t->swap_xy;
    snprintf(why, n, "glass addressed with x and y %s", t->swap_xy ? "swapped" : "unswapped");
    return true;
}

static bool m_gap(truth_t *t, int which, char *why, size_t n)
{
    if (!lcd_ctrl(t, why, n)) return false;
    if (which == 0) t->gap_x += 20; else t->gap_y += 20;
    snprintf(why, n, "glass RAM offset %s +20 px against the prior", which == 0 ? "x" : "y");
    return true;
}

static bool rgb_truth(const truth_t *t, char *why, size_t n)
{
    if (t->bus != BUS_RGB) {
        snprintf(why, n, "not an rgb truth");
        return false;
    }
    return true;
}

static bool m_pclk_max(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!rgb_truth(t, why, n)) return false;
    t->pclk_max = 6 * 1000 * 1000;
    t->pclk_min = 2 * 1000 * 1000;
    snprintf(why, n, "glass loses lock above 6 MHz (noise)");
    return true;
}

static bool m_pclk_min(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!rgb_truth(t, why, n)) return false;
    t->pclk_min = 28 * 1000 * 1000;
    t->pclk_max = 40 * 1000 * 1000;
    snprintf(why, n, "glass flickers below 28 MHz");
    return true;
}

static bool m_edge(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!rgb_truth(t, why, n)) return false;
    t->edge_sensitive = true;
    t->pclk_neg = !t->pclk_neg;
    snprintf(why, n, "edge-sensitive glass sampling on the %s edge",
             t->pclk_neg ? "falling" : "rising");
    return true;
}

static bool m_de_idle(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!rgb_truth(t, why, n)) return false;
    t->de_idle_high = !t->de_idle_high;
    snprintf(why, n, "glass needs DE idling %s", t->de_idle_high ? "high" : "low");
    return true;
}

static bool m_sync_idle(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!rgb_truth(t, why, n)) return false;
    t->hv_mode = true;
    t->hsync_idle_low = !t->hsync_idle_low;
    snprintf(why, n, "HV glass needs hsync idling %s", t->hsync_idle_low ? "low" : "high");
    return true;
}

static bool m_swap_sig(truth_t *t, int which, char *why, size_t n)
{
    probe_candidate_t *c;
    probe_board_t *b;
    if (!rgb_truth(t, why, n) || !prior_pair(t, &c, &b, why, n)) return false;
    int a = which == 0 ? 0 : 1, z = which == 0 ? 1 : 2;   /* de/vsync, vsync/hsync */
    int8_t x = c->sig[a];
    c->sig[a] = c->sig[z];
    c->sig[z] = x;
    if (b) { int y = b->sig[a]; b->sig[a] = b->sig[z]; b->sig[z] = y; }
    if (which == 1) t->hv_mode = true;
    snprintf(why, n, "prior has %s exchanged%s", which == 0 ? "DE and VSYNC"
             : "VSYNC and HSYNC", which == 1 ? " (HV glass)" : "");
    return true;
}

static bool m_lit_blank(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    probe_candidate_t *c;
    probe_board_t *b;
    if (!rgb_truth(t, why, n) || !prior_pair(t, &c, &b, why, n)) return false;
    int w = t->w == 800 ? 1024 : 800, h = t->w == 800 ? 600 : 480;
    c->width = (int16_t) w;
    c->height = (int16_t) h;
    if (b) { b->width = w; b->height = h; }
    t->wrong_geometry = GEO_LIT_BLANK;
    t->box_size = "";
    snprintf(why, n, "prior declares %dx%d (glass %dx%d), and a wrong size leaves this "
             "glass lit and blank; nothing on the box", w, h, t->w, t->h);
    return true;
}

static bool lamp(const truth_t *t, char *why, size_t n)
{
    if (t->epaper || t->bl_pin < 0) {
        snprintf(why, n, "no lamp to find");
        return false;
    }
    return true;
}

static bool m_rest_lit(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!lamp(t, why, n)) return false;
    t->bl_rest_lit = true;
    t->bl_role = PR_PULLUP;
    snprintf(why, n, "lamp lit at rest (a pull-up on GPIO %d); driving it %s darkens it",
             t->bl_pin, t->bl_active ? "low" : "high");
    return true;
}

static bool m_always_on(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!lamp(t, why, n)) return false;
    int was = t->bl_pin;
    t->bl_pin = -1;
    t->bl_rest_lit = true;
    snprintf(why, n, "lamp wired always on; the prior still names GPIO %d", was);
    return true;
}

/* An LED may not sit on anything the truth itself wires. */
static bool truth_uses(const truth_t *t, int p)
{
    bool used = false;
    for (int k = 0; k < 8; k++) used |= t->sig[k] == p;
    for (int k = 0; k < 16; k++) used |= t->data[k] == p;
    for (int k = 0; k < t->n_extra; k++) used |= t->extra[k].gpio == p;
    return used;
}

static bool m_led(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    probe_candidate_t *c;
    probe_board_t *b;
    if (!lamp(t, why, n) || !prior_pair(t, &c, &b, why, n)) return false;
    int p = mutant_free_bl_pin(t, truth_uses);
    if (p < 0) {
        snprintf(why, n, "no free corpus backlight pin for an LED");
        return false;
    }
    t->led_pin = p;
    int slot = pl_backlight_slot((pl_bus_t) t->bus);
    c->sig[slot] = -1;
    if (b) b->sig[slot] = -1;
    snprintf(why, n, "an on-board LED on GPIO %d (a corpus backlight pin); the prior "
             "names no backlight", p);
    return true;
}

/* The truth sets issue 7 uses, beyond wave 1's (wave1.c's applies()). */
bool cov_applies(const mutant_t *m, const truth_t *t)
{
    const char *a = m->applies;
    bool lcd = !t->epaper && !(t->no_driver && !t->epaper);
    if (!strcmp(a, "spi+i80")) return lcd && (t->bus == BUS_SPI || t->bus == BUS_I80);
    if (!strcmp(a, "any")) return lcd || t->epaper;
    if (!strcmp(a, "rgb")) return lcd && t->bus == BUS_RGB;
    if (!strcmp(a, "lcd")) return lcd && t->bl_pin >= 0;
    return false;
}

/* @req HW-78. The corpus field the re-harvest will state: the prior map names the truth's switched rail. */
static bool m_power_enable(truth_t *t, int arg, char *why, size_t n)   // namecheck: ok the mutant signature every entry here shares
{
    (void) arg;
    probe_candidate_t *candidate = mutant_prior(t);
    if (t->rail_pin < 0 || !candidate) {
        snprintf(why, n, "the truth has no switched rail, or no prior map");
        return false;
    }
    candidate->power_enable[0] = (int8_t) t->rail_pin;
    candidate->power_enable[1] = (int8_t) t->rail_level;
    snprintf(why, n, "%s names GPIO %d as its power enable", candidate->id, t->rail_pin);
    return true;
}

const mutant_t COV_MUTANTS[] = {
    {7, "corpus_power_enable", "backlight", "spi+i80", m_power_enable, 0},
    {7, "bgr_flip", "colour", "spi+i80", m_bgr, 0},
    {7, "invert_flip", "colour", "spi+i80", m_invert, 0},
    {7, "mirror_x", "geometry", "any", m_mirror, 1},
    {7, "mirror_y", "geometry", "any", m_mirror, 2},
    {7, "mirror_xy", "geometry", "any", m_mirror, 3},
    {7, "swap_xy", "geometry", "spi+i80", m_swap_xy, 0},
    {7, "gap_x+20", "geometry", "spi+i80", m_gap, 0},
    {7, "gap_y+20", "geometry", "spi+i80", m_gap, 1},
    {7, "pclk_too_fast", "pclk", "rgb", m_pclk_max, 0},
    {7, "pclk_too_slow", "pclk", "rgb", m_pclk_min, 0},
    {7, "pclk_edge", "pclk", "rgb", m_edge, 0},
    {7, "de_idle_flip", "geometry", "rgb", m_de_idle, 0},
    {7, "hsync_idle_flip", "geometry", "rgb", m_sync_idle, 0},
    {7, "de_vsync_swapped", "geometry", "rgb", m_swap_sig, 0},
    {7, "vsync_hsync_swapped", "geometry", "rgb", m_swap_sig, 1},
    {7, "lit_blank_size", "geometry", "rgb", m_lit_blank, 0},
    {7, "bl_rest_lit", "backlight", "lcd", m_rest_lit, 0},
    {7, "bl_always_on", "backlight", "lcd", m_always_on, 0},
    {7, "board_led", "backlight", "lcd", m_led, 0},
};
const int N_COV_MUTANTS = (int) (sizeof(COV_MUTANTS) / sizeof(COV_MUTANTS[0]));
