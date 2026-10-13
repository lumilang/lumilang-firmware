/* Wave 1's mutants: one value changed in the probe's prior (the board file
 * and corpus entry for the truth's own id), or - where the prior carries no
 * such field - in the truth's physics. Each says what it changed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backtest.h"
#include "board_profiles.h"
#include "tables.h"

/* The prior for this truth: its corpus entry and, for an owned board, its
 * board file. */
struct probe_candidate_s *mutant_prior(const truth_t *t)
{
    return sim_candidate(t->prior_id ? t->prior_id : t->id);
}

static void set_data_both(const truth_t *t, const int8_t *data)
{
    probe_candidate_t *c = mutant_prior(t);
    probe_board_t *b = sim_board(t->prior_id ? t->prior_id : t->id);
    for (int i = 0; i < 16; i++) {
        if (c) c->data[i] = data[i];
        if (b) b->data[i] = data[i];
    }
}

static bool colour_prior(const truth_t *t, char *why, size_t n)
{
    probe_candidate_t *c = mutant_prior(t);
    if (!c) {
        snprintf(why, n, "no prior entry carries this board's id");
        return false;
    }
    if ((c->bus != BUS_RGB && c->bus != BUS_I80) || c->data_width < 16) {
        snprintf(why, n, "not a 16-line rgb or i80 map");
        return false;
    }
    return true;
}

static bool m_baseline(truth_t *t, int arg, char *why, size_t n)
{
    (void) t; (void) arg;
    snprintf(why, n, "unchanged");
    return true;
}

static bool permute(truth_t *t, const int *perm, const char *what, char *why,
                    size_t n)
{
    if (!colour_prior(t, why, n)) {
        return false;
    }
    probe_candidate_t *c = mutant_prior(t);
    int8_t d[16];
    for (int i = 0; i < 16; i++) {
        d[i] = c->data[perm[i]];
    }
    set_data_both(t, d);
    snprintf(why, n, "%s", what);
    return true;
}

static bool m_rb_swap(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    static const int P[16] = {11, 12, 13, 14, 15, 5, 6, 7, 8, 9, 10, 0, 1, 2, 3, 4};
    return permute(t, P, "data B0-B4 and R0-R4 exchanged", why, n);
}

static bool m_bytes_swap(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    static const int P[16] = {8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7};
    return permute(t, P, "data D0-D7 and D8-D15 exchanged", why, n);
}

static bool m_green_pair(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    static const int P[16] = {0, 1, 2, 3, 4, 6, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    return permute(t, P, "data G0 and G1 (bits 5, 6) transposed", why, n);
}

static bool m_cross_pair(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    static const int P[16] = {0, 1, 2, 3, 5, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    return permute(t, P, "data B4 and G0 (bits 4, 5) transposed", why, n);
}

static bool m_red_reversed(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    static const int P[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 15, 14, 13, 12, 11};
    return permute(t, P, "data R0-R4 reversed", why, n);
}

/* A pin no part of the truth uses, the lowest the chip allows. */
static int unused_pin(const truth_t *t, const probe_candidate_t *c)
{
    for (int p = 1; p <= 48; p++) {
        if (pl_pin_reserved(t->chip, 0, p) || p == 0) continue;
        if (pl_native_usb_relaxed(t->chip, false, p) == false && (p == 19 || p == 20)
            && t->chip != PL_CHIP_ESP32) continue;
        bool used = p == t->bl_pin || p == t->t_sda || p == t->t_scl
                 || p == t->t_int || p == t->led_pin;
        for (int k = 0; k < 8; k++) used |= t->sig[k] == p || c->sig[k] == p;
        for (int k = 0; k < 16; k++) used |= t->data[k] == p || c->data[k] == p;
        for (int k = 0; k < 3; k++) used |= t->init_spi[k] == p;
        for (int k = 0; k < t->n_extra; k++) used |= t->extra[k].gpio == p;
        if (!used) return p;
    }
    return -1;
}

static bool m_red_msb_gpio(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!colour_prior(t, why, n)) {
        return false;
    }
    probe_candidate_t *c = mutant_prior(t);
    int p = unused_pin(t, c);
    if (p < 0) {
        snprintf(why, n, "no unused pin to move R4 to");
        return false;
    }
    int8_t d[16];
    memcpy(d, c->data, 16);
    int was = d[15];
    d[15] = (int8_t) p;
    set_data_both(t, d);
    snprintf(why, n, "data R4 (bit 15) on GPIO %d instead of %d", p, was);
    return true;
}

/* ---- issue 2: the controller's init ------------------------------------ */
static bool st7701_prior(const truth_t *t, char *why, size_t n)
{
    if (!t->needs_init) {
        snprintf(why, n, "the truth's controller scans without an init");
        return false;
    }
    signed char ip[3] = {(signed char) t->init_spi[0], (signed char) t->init_spi[1],
                         (signed char) t->init_spi[2]};
    if (!pl_panel_init_pins_usable(ip)) {
        snprintf(why, n, "the truth's init bus is not on GPIOs");
        return false;
    }
    if (!mutant_prior(t)) {
        snprintf(why, n, "no prior entry carries this board's id");
        return false;
    }
    return true;
}

static bool set_ctrl(truth_t *t, int retained, const char *ctrl, char *why, size_t n)
{
    if (!st7701_prior(t, why, n)) {
        return false;
    }
    t->init_retained = retained;
    probe_candidate_t *c = mutant_prior(t);
    probe_board_t *b = sim_board(t->prior_id ? t->prior_id : t->id);
    c->controller = ctrl;
    if (b) b->controller = ctrl;
    snprintf(why, n, "controller \"%s\"; init %s", ctrl,
             retained ? "retained from a previous firmware" : "not retained");
    return true;
}

static bool m_init_base(truth_t *t, int retained, char *why, size_t n)
{
    if (!st7701_prior(t, why, n)) {
        return false;
    }
    t->init_retained = retained;
    snprintf(why, n, "unchanged; init %s",
             retained ? "retained from a previous firmware" : "not retained");
    return true;
}

static bool m_ctrl_unknown(truth_t *t, int r, char *why, size_t n)
{
    return set_ctrl(t, r, "unknown", why, n);
}

static bool m_ctrl_tcon(truth_t *t, int r, char *why, size_t n)
{
    return set_ctrl(t, r, "ST7262", why, n);
}

static bool m_init_missing(truth_t *t, int r, char *why, size_t n)
{
    if (!st7701_prior(t, why, n)) {
        return false;
    }
    t->init_retained = r;
    probe_candidate_t *c = mutant_prior(t);
    c->init_spi[0] = c->init_spi[1] = c->init_spi[2] = -1;
    snprintf(why, n, "init bus not recorded (-1,-1,-1); init %s",
             r ? "retained" : "not retained");
    return true;
}

static bool m_init_swapped(truth_t *t, int r, char *why, size_t n)
{
    if (!st7701_prior(t, why, n)) {
        return false;
    }
    t->init_retained = r;
    probe_candidate_t *c = mutant_prior(t);
    int8_t sck = c->init_spi[1];
    c->init_spi[1] = c->init_spi[2];
    c->init_spi[2] = sck;
    snprintf(why, n, "init sck and sda exchanged; init %s", r ? "retained" : "not retained");
    return true;
}

/* ---- issue 3: the lamp ---------------------------------------------------- */
static bool lamp_truth(const truth_t *t, char *why, size_t n)
{
    if (t->epaper || t->bl_pin < 0) {
        snprintf(why, n, "no lamp to find");
        return false;
    }
    if (!mutant_prior(t)) {
        snprintf(why, n, "no prior entry carries this board's id");
        return false;
    }
    return true;
}

static void set_bl_both(const truth_t *t, int pin)
{
    probe_candidate_t *c = mutant_prior(t);
    probe_board_t *b = sim_board(t->prior_id ? t->prior_id : t->id);
    int slot = pl_backlight_slot((pl_bus_t) c->bus);
    c->sig[slot] = (int8_t) pin;
    if (b) b->sig[slot] = pin;
}

static bool m_bl_circuit(truth_t *t, int pinned, char *why, size_t n)
{
    if (!lamp_truth(t, why, n)) {
        return false;
    }
    t->bl_role = pinned ? PR_BL_PINNED : PR_BL_GATE;
    snprintf(why, n, "unchanged; lamp behind %s", pinned ? "a stiff pull-down (pinned)"
                                                         : "a gate pull-down");
    return true;
}

/* The first corpus backlight pin, other than the truth's own, that neither
 * the prior map nor the touch bus uses (nor `also_used`, when given). */
int mutant_free_bl_pin(const truth_t *t, bool (*also_used)(const truth_t *t, int p))
{
    int pins[64];
    int np = rom_role_pins("backlight", pins, 64);
    const probe_candidate_t *c = mutant_prior(t);
    for (int i = 0; i < np; i++) {
        int p = pins[i];
        if (p == t->bl_pin || pl_pin_reserved(t->chip, 0, p)) continue;
        bool used = false;
        for (int k = 0; k < 8; k++) used |= c->sig[k] == p;
        for (int k = 0; k < 16; k++) used |= c->data[k] == p;
        used |= p == t->t_sda || p == t->t_scl || p == t->t_int;
        if (!used && (!also_used || !also_used(t, p))) return p;
    }
    return -1;
}

static bool m_bl_wrong_pin(truth_t *t, int pinned, char *why, size_t n)
{
    if (!lamp_truth(t, why, n)) {
        return false;
    }
    t->bl_role = pinned ? PR_BL_PINNED : PR_BL_GATE;
    int p = mutant_free_bl_pin(t, NULL);
    if (p >= 0) {
        set_bl_both(t, p);
        snprintf(why, n, "backlight GPIO %d in the prior (the board's is %d); %s",
                 p, t->bl_pin, pinned ? "pinned" : "gate");
        return true;
    }
    snprintf(why, n, "no other corpus backlight pin is free on this map");
    return false;
}

static bool m_bl_unknown(truth_t *t, int pinned, char *why, size_t n)
{
    if (!lamp_truth(t, why, n)) {
        return false;
    }
    t->bl_role = pinned ? PR_BL_PINNED : PR_BL_GATE;
    set_bl_both(t, -1);
    snprintf(why, n, "backlight unknown (-1) in the prior; %s", pinned ? "pinned" : "gate");
    return true;
}

static bool m_bl_active_low(truth_t *t, int pinned, char *why, size_t n)
{
    if (!lamp_truth(t, why, n)) {
        return false;
    }
    t->bl_role = pinned ? PR_BL_PINNED : PR_BL_GATE;
    t->bl_active = 0;
    snprintf(why, n, "the lamp lights with its pin LOW (prior says nothing); %s",
             pinned ? "pinned" : "gate");
    return true;
}

/* ---- issue 4: geometry ---------------------------------------------------- */
static const int SIZES[][2] = {{800, 480}, {480, 480}, {480, 272}, {1024, 600},
                               {320, 480}};

static bool rgb_prior(const truth_t *t, char *why, size_t n)
{
    if (t->bus != BUS_RGB || !mutant_prior(t)) {
        snprintf(why, n, "not an rgb truth with a prior entry");
        return false;
    }
    return true;
}

static bool size_to(truth_t *t, int which, bool box, char *why, size_t n)
{
    if (!rgb_prior(t, why, n)) {
        return false;
    }
    int k = -1, seen = 0;
    for (size_t i = 0; i < sizeof(SIZES) / sizeof(SIZES[0]); i++) {
        if (SIZES[i][0] == t->w && SIZES[i][1] == t->h) continue;
        if (seen++ == which) { k = (int) i; break; }
    }
    if (k < 0) {
        snprintf(why, n, "no such other size");
        return false;
    }
    probe_candidate_t *c = mutant_prior(t);
    probe_board_t *b = sim_board(t->prior_id ? t->prior_id : t->id);
    c->width = (int16_t) SIZES[k][0];
    c->height = (int16_t) SIZES[k][1];
    if (b) { b->width = SIZES[k][0]; b->height = SIZES[k][1]; }
    if (!box) {
        t->box_size = "";
    }
    snprintf(why, n, "prior declares %dx%d (glass %dx%d); %s", SIZES[k][0],
             SIZES[k][1], t->w, t->h, box ? "box size typed" : "nothing on the box");
    return true;
}

static bool m_size_box(truth_t *t, int which, char *why, size_t n)
{
    return size_to(t, which, true, why, n);
}

static bool m_size_nobox(truth_t *t, int which, char *why, size_t n)
{
    return size_to(t, which, false, why, n);
}

/* The same offsets on a glass taken to run in HV mode whatever its kind: the
 * TCON truths otherwise never show a porch fault (report-intro: DE mode). */
static bool m_hstart(truth_t *t, int delta, char *why, size_t n);

static bool m_hstart_as_hv(truth_t *t, int delta, char *why, size_t n)
{
    if (t->bus == BUS_RGB && !t->hv_mode) {
        t->hv_mode = true;
    }
    bool ok = m_hstart(t, delta, why, n);
    if (ok) {
        size_t l = strlen(why);
        snprintf(why + l, n - l, " (glass taken as HV mode)");
    }
    return ok;
}

static bool m_hstart(truth_t *t, int delta, char *why, size_t n)
{
    if (!rgb_prior(t, why, n) || !t->hv_mode) {
        snprintf(why, n, "not an hv-mode rgb truth");
        return false;
    }
    if (t->hstart - delta < 1) {
        snprintf(why, n, "the seed's line start is %d px, so no glass can show the "
                 "picture %d px right of it", t->hstart, delta);
        return false;
    }
    t->hstart -= delta;           /* +delta: the probe's porch puts it delta right */
    snprintf(why, n, "glass starts its line %d px %s the probe's seed", abs(delta),
             delta > 0 ? "before" : "after");
    return true;
}

/* ---- issue 5: panel class --------------------------------------------------- */
static bool epaper_truth(const truth_t *t, char *why, size_t n)
{
    if (!t->epaper) {
        snprintf(why, n, "not an e-paper truth");
        return false;
    }
    return true;
}

static bool m_ep_base(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!epaper_truth(t, why, n)) return false;
    snprintf(why, n, "unchanged");
    return true;
}

static bool m_ep_ctrl(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!epaper_truth(t, why, n) || !mutant_prior(t)) return false;
    mutant_prior(t)->controller = "unknown";
    probe_board_t *b = sim_board(t->prior_id ? t->prior_id : t->id);
    if (b) b->controller = "unknown";
    snprintf(why, n, "controller unknown in the prior");
    return true;
}

static bool m_ep_busy(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!epaper_truth(t, why, n) || !mutant_prior(t)) return false;
    mutant_prior(t)->sig[7] = -1;
    probe_board_t *b = sim_board(t->prior_id ? t->prior_id : t->id);
    if (b) b->sig[7] = -1;
    snprintf(why, n, "BUSY pin not recorded in the prior");
    return true;
}

/* ---- issue 6: the pixel clock ------------------------------------------- */
/* The prior's pixel clock, in its corpus entry and its board file. */
static void set_prior_pclk(const truth_t *t, int pin)
{
    mutant_prior(t)->sig[3] = (int8_t) pin;
    probe_board_t *b = sim_board(t->prior_id ? t->prior_id : t->id);
    if (b) b->sig[3] = pin;
}

static bool is_corpus_pclk(int p)
{
    int pins[48];
    int np = rom_role_pins("pclk", pins, 48);
    for (int i = 0; i < np; i++) {
        if (pins[i] == p) return true;
    }
    return false;
}

static bool m_pclk(truth_t *t, int rank, char *why, size_t n)
{
    if (!rgb_prior(t, why, n)) {
        return false;
    }
    probe_candidate_t *c = mutant_prior(t);
    int pins[48];
    int np = rom_role_pins("pclk", pins, 48);
    int seen = 0;
    for (int i = 0; i < np; i++) {
        int p = pins[i];
        if (p == t->sig[3] || pl_pin_reserved(t->chip, 0, p)) continue;
        bool used = false;
        for (int k = 0; k < 8; k++) used |= c->sig[k] == p;
        for (int k = 0; k < 16; k++) used |= c->data[k] == p;
        if (used) continue;
        if (seen++ == rank) {
            set_prior_pclk(t, p);
            snprintf(why, n, "prior pclk GPIO %d (corpus pclk rank %d); the board's is %d",
                     p, rank + 1, t->sig[3]);
            return true;
        }
    }
    snprintf(why, n, "not enough corpus pclk pins free on this map");
    return false;
}

static bool m_pclk_offlist(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!rgb_prior(t, why, n)) {
        return false;
    }
    int p = unused_pin(t, mutant_prior(t));
    if (p < 0 || is_corpus_pclk(p)) {
        snprintf(why, n, "the lowest unused pin is missing or a corpus pclk pin");
        return false;
    }
    set_prior_pclk(t, p);
    snprintf(why, n, "prior pclk GPIO %d, a pin no corpus map clocks from", p);
    return true;
}

static bool m_truth_pclk_offlist(truth_t *t, int arg, char *why, size_t n)
{
    (void) arg;
    if (!rgb_prior(t, why, n)) {
        return false;
    }
    probe_candidate_t *c = mutant_prior(t);
    for (int p = 1; p <= 48; p++) {
        if (is_corpus_pclk(p) || pl_pin_reserved(t->chip, 0, p)) continue;
        if ((p == 19 || p == 20) && !t->uart_bridge) continue;
        bool used = p == t->bl_pin || p == t->t_sda || p == t->t_scl;
        for (int k = 0; k < 8; k++) used |= t->sig[k] == p || c->sig[k] == p;
        for (int k = 0; k < 16; k++) used |= t->data[k] == p;
        for (int k = 0; k < t->n_extra; k++) used |= t->extra[k].gpio == p;
        if (used) continue;
        int was = t->sig[3];
        t->sig[3] = p;
        snprintf(why, n, "the board clocks from GPIO %d, which no corpus map uses "
                 "(prior keeps %d)", p, was);
        return true;
    }
    snprintf(why, n, "no free pin outside the corpus pclk list");
    return false;
}

const mutant_t MUTANTS[] = {
    {1, "baseline", "colour", "rgb+i80", m_baseline, 0},
    {1, "rb_swap", "colour", "rgb+i80", m_rb_swap, 0},
    {1, "bytes_swap", "colour", "rgb+i80", m_bytes_swap, 0},
    {1, "green_pair", "colour", "rgb+i80", m_green_pair, 0},
    {1, "cross_pair", "colour", "rgb+i80", m_cross_pair, 0},
    {1, "red_msb_gpio", "colour", "rgb+i80", m_red_msb_gpio, 0},
    {1, "red_reversed", "colour", "rgb+i80", m_red_reversed, 0},
    {2, "baseline", "init", "st7701", m_init_base, 0},
    {2, "baseline+retained", "init", "st7701", m_init_base, 1},
    {2, "ctrl_unknown", "init", "st7701", m_ctrl_unknown, 0},
    {2, "ctrl_unknown+retained", "init", "st7701", m_ctrl_unknown, 1},
    {2, "ctrl_tcon", "init", "st7701", m_ctrl_tcon, 0},
    {2, "ctrl_tcon+retained", "init", "st7701", m_ctrl_tcon, 1},
    {2, "init_pins_missing", "init", "st7701", m_init_missing, 0},
    {2, "init_pins_missing+retained", "init", "st7701", m_init_missing, 1},
    {2, "init_sck_sda_swapped", "init", "st7701", m_init_swapped, 0},
    {2, "init_sck_sda_swapped+retained", "init", "st7701", m_init_swapped, 1},
    {3, "baseline", "backlight", "lcd", m_bl_circuit, 0},
    {3, "baseline/pinned", "backlight", "lcd", m_bl_circuit, 1},
    {3, "bl_wrong_pin", "backlight", "lcd", m_bl_wrong_pin, 0},
    {3, "bl_wrong_pin/pinned", "backlight", "lcd", m_bl_wrong_pin, 1},
    {3, "bl_unknown", "backlight", "lcd", m_bl_unknown, 0},
    {3, "bl_unknown/pinned", "backlight", "lcd", m_bl_unknown, 1},
    {3, "bl_active_low", "backlight", "lcd", m_bl_active_low, 0},
    {3, "bl_active_low/pinned", "backlight", "lcd", m_bl_active_low, 1},
    {4, "baseline", "geometry", "rgb", m_baseline, 0},
    {4, "size_other1(box)", "geometry", "rgb", m_size_box, 0},
    {4, "size_other2(box)", "geometry", "rgb", m_size_box, 1},
    {4, "size_other1(no box)", "geometry", "rgb", m_size_nobox, 0},
    {4, "size_other2(no box)", "geometry", "rgb", m_size_nobox, 1},
    {4, "size_other3(no box)", "geometry", "rgb", m_size_nobox, 2},
    {4, "hstart+13", "geometry", "rgb(hv)", m_hstart, 13},
    {4, "hstart-13", "geometry", "rgb(hv)", m_hstart, -13},
    {4, "hstart+40", "geometry", "rgb(hv)", m_hstart, 40},
    {4, "hstart-40", "geometry", "rgb(hv)", m_hstart, -40},
    {4, "hstart+13(as hv)", "geometry", "rgb(as hv)", m_hstart_as_hv, 13},
    {4, "hstart-13(as hv)", "geometry", "rgb(as hv)", m_hstart_as_hv, -13},
    {4, "hstart+40(as hv)", "geometry", "rgb(as hv)", m_hstart_as_hv, 40},
    {4, "hstart-40(as hv)", "geometry", "rgb(as hv)", m_hstart_as_hv, -40},
    {5, "baseline", "class", "epaper", m_ep_base, 0},
    {5, "ctrl_unknown", "class", "epaper", m_ep_ctrl, 0},
    {5, "busy_missing", "class", "epaper", m_ep_busy, 0},
    {6, "baseline", "pclk", "rgb", m_baseline, 0},
    {6, "pclk_freq1", "pclk", "rgb", m_pclk, 0},
    {6, "pclk_freq2", "pclk", "rgb", m_pclk, 1},
    {6, "pclk_offlist", "pclk", "rgb", m_pclk_offlist, 0},
    {6, "truth_pclk_offlist", "pclk", "rgb", m_truth_pclk_offlist, 0},
};
const int N_MUTANTS = (int) (sizeof(MUTANTS) / sizeof(MUTANTS[0]));
