/* The operator: answers every question from what the world model puts on
 * the glass. Its perception is its own - colour names from a hue angle - and
 * with no honest option it takes probe_ask's escape (PROBING.md section 6,
 * rule 2). op_cfg injects the fallible variants. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "panel_map.h"
#include "probe.h"
#include "sim.h"
#include "simop.h"
#include "board_io_letter.h"

op_cfg_t op_cfg;
op_log_t op_log;
void (*op_on_runaway)(void);
int (*op_ask_hook)(const char *id, const char *q, const void *opts, size_t n,
                   const char *honest, int idx, int flags, int k);
void (*op_line_hook)(const char *id, char *line, size_t n);

static scene_t s_prev, s_cur;
static bool s_have_prev;
static bool s_prev_lit;           /* the lamp as the last look ended */
static bool s_baseline_dark = true;
static char s_text_id[64];
static char s_describe[160];

/* ---- perception ---------------------------------------------------------- */
const char *op_hue_name(unsigned rgb)
{
    double r = (rgb >> 16 & 255) / 255.0, g = (rgb >> 8 & 255) / 255.0,
           b = (rgb & 255) / 255.0;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b));
    if (mx < 0.16) {
        return "black";
    }
    double sat = (mx - mn) / mx;
    if (sat < 0.25) {
        return "white";
    }
    double h;
    if (mx == r) {
        h = 60.0 * fmod((g - b) / (mx - mn), 6.0);
    } else if (mx == g) {
        h = 60.0 * ((b - r) / (mx - mn) + 2.0);
    } else {
        h = 60.0 * ((r - g) / (mx - mn) + 4.0);
    }
    if (h < 0) {
        h += 360.0;
    }
    if (h < 20 || h >= 330) return "red";
    if (h < 70) return "yellow";
    if (h < 160) return "green";
    if (h < 200) return "cyan";
    if (h < 260) return "blue";
    return "purple";
}

static double brightness(unsigned rgb)
{
    unsigned r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
    unsigned m = r > g ? (r > b ? r : b) : (g > b ? g : b);
    return m / 255.0;
}

static unsigned bar_rgb(const scene_t *s, int i)
{
    int w = s->glass_w > 0 ? s->glass_w : 240, h = s->glass_h > 0 ? s->glass_h : 240;
    return world_glass_rgb(s, (2 * i + 1) * w / 8, h / 2);
}

/* Are the four bars there, and what does each look like? */
static bool bars_present(const scene_t *s)
{
    int distinct = 0;
    for (int i = 0; i < 4; i++) {
        if (strcmp(op_hue_name(bar_rgb(s, i)), "black")) {
            distinct++;
        }
    }
    return distinct >= 2;
}

static bool bars_right(const scene_t *s)
{
    static const char *WANT[4] = {"red", "green", "blue", "white"};
    for (int i = 0; i < 4; i++) {
        if (strcmp(op_hue_name(bar_rgb(s, i)), WANT[i])) {
            return false;
        }
    }
    return true;
}

/* The sixteen bit-stripes as a person reads them: each stripe's brightness,
 * 0 where too dark to see, and which group its hue belongs to (-1 none).
 * Groups are where stripes should sit - blue 0-4, green 5-10, red 11-15. */
static const int SG_LO[3] = {0, 5, 11}, SG_N[3] = {5, 6, 5};
static const char *const SG_HUE[3] = {"blue", "green", "red"};

static void stripes_look(const scene_t *s, double br[16], int hue[16])
{
    int w = s->glass_w > 0 ? s->glass_w : 240, h = s->glass_h > 0 ? s->glass_h : 240;
    for (int i = 0; i < 16; i++) {
        unsigned c = world_glass_rgb(s, (2 * i + 1) * w / 32, h / 2);
        const char *n = op_hue_name(c);
        br[i] = strcmp(n, "black") ? brightness(c) : 0.0;
        hue[i] = -1;
        for (int g = 0; g < 3; g++) {
            hue[i] = strcmp(n, SG_HUE[g]) ? hue[i] : g;
        }
    }
}

/* One group: its visible stripes' single hue (-2 mixed, -1 none seen), how
 * many are its own colour, and whether it brightens or dims to the right. */
typedef struct { int hue, own, foreign; bool rising, falling; } sg_t;

static sg_t stripes_group(const double *br, const int *hue, int g)
{
    sg_t r = {-1, 0, 0, true, true};
    for (int i = SG_LO[g]; i < SG_LO[g] + SG_N[g]; i++) {
        if (i > SG_LO[g]) {
            r.rising &= br[i] >= br[i - 1];
            r.falling &= !(br[i] > br[i - 1] && br[i - 1] > 0.0);
        }
        if (br[i] == 0.0) {
            continue;
        }
        r.own += hue[i] == g;
        r.foreign += hue[i] != g;
        r.hue = (r.hue == -1 || r.hue == hue[i]) ? hue[i] : -2;
    }
    r.rising &= br[SG_LO[g] + SG_N[g] - 1] > 0.0;
    return r;
}

static const char *stripes_seen(const scene_t *s, const char **group)
{
    double br[16];
    int hue[16];
    stripes_look(s, br, hue);
    sg_t g[3];
    int foreign = 0, rising = 0, distinct = 0;
    for (int i = 0; i < 3; i++) {
        g[i] = stripes_group(br, hue, i);
        foreign += g[i].foreign;
        rising += g[i].rising;
        distinct += g[i].hue >= 0 && g[i].hue != g[(i + 1) % 3].hue
                    && g[i].hue != g[(i + 2) % 3].hue;
    }
    if (!foreign && rising == 3) return "ok";
    if (foreign && distinct == 3) return "order";
    for (int i = 0; !foreign && rising == 2 && i < 3; i++) {
        if (!g[i].rising && g[i].own >= 2 && g[i].falling) {
            *group = SG_HUE[i];
            return "reversed";
        }
    }
    return "jumbled";
}

/* Questions the two colour checks added in refine.c ask (stripes, green
 * fill); NULL with s_describe set for any id with no rule at all. */
static const char *colour_check_seen(const char *id, const scene_t *s)
{
    bool picture = s->lit && s->kind == G_PICTURE;
    if (!strcmp(id, "refine.stripes") || !strcmp(id, "refine.stripes.group")) {
        const char *g = "blue", *a = picture ? stripes_seen(s, &g) : NULL;
        snprintf(s_describe, sizeof s_describe, "no stripes on the glass");
        return (a && strcmp(id, "refine.stripes")) ? g : a;
    }
    if (!strcmp(id, "refine.green")) {
        const char *h = picture ? op_hue_name(world_glass_rgb(s, s->glass_w / 2,
                                                              s->glass_h / 2)) : "";
        return !strcmp(h, "green") ? "green"
             : (!strcmp(h, "red") || !strcmp(h, "purple")) ? "red" : "other";
    }
    snprintf(s_describe, sizeof s_describe, "the operator has no rule for %s", id);
    return NULL;
}

/* Is any of the square visible in this glass corner? 0 TL 1 TR 2 BL 3 BR. A
 * person sees a sliver as "the square, cut off", not as "missing". */
static bool square_at(const scene_t *s, int corner, unsigned want)
{
    int w = s->glass_w, h = s->glass_h;
    for (int dy = 0; dy < 64; dy += 2) {
        for (int dx = 0; dx < 64; dx += 2) {
            int x = (corner & 1) ? w - 1 - dx : dx;
            int y = (corner & 2) ? h - 1 - dy : dy;
            unsigned c = world_glass_rgb(s, x, y);
            if (strcmp(op_hue_name(c), "black") && !strcmp(op_hue_name(c), op_hue_name(want))) {
                return true;
            }
        }
    }
    return false;
}

static int px_to_mm(int px)
{
    double d = sqrt((double) T.w * T.w + (double) T.h * T.h);
    double mm = d > 0 && T.diag_mm > 0 ? abs(px) * (double) T.diag_mm / d : abs(px) / 6.5;
    return (int) (mm + 0.5);
}

/* ---- the state a question is asked about ------------------------------------ */
uint64_t op_fnv(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

uint64_t op_state_sig(const char *id, const char *q, const void *vo, size_t n)
{
    const probe_option_t *o = vo;
    uint64_t h = op_fnv(1469598103934665603ull, id, strlen(id) + 1);
    h = op_fnv(h, q, strlen(q) + 1);
    for (size_t i = 0; i < n; i++) {
        h = op_fnv(h, o[i].value, strlen(o[i].value) + 1);
    }
    lcd_state_t l = g_lcd;
    l.fb = NULL;
    h = op_fnv(h, &l, sizeof l);
    h = op_fnv(h, g_gpio.mode, sizeof g_gpio.mode);
    return op_fnv(h, g_gpio.pull, sizeof g_gpio.pull);
}

/* ---- answering ------------------------------------------------------------ */
static int find(const probe_option_t *o, size_t n, const char *v)
{
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(o[i].value, v)) {
            return (int) i;
        }
    }
    return -1;
}

static bool is_glass_question(const char *id)
{
    return !strncmp(id, "bl.", 3) || !strncmp(id, "rgb.", 4)
        || !strcmp(id, "discover.saw") || !strncmp(id, "rescue.", 7)
        || !strncmp(id, "refine.", 7) || !strncmp(id, "panel.", 6)
        || !strcmp(id, "rst.split") || !strcmp(id, "bus.stripes") || !strcmp(id, "lamp.lit") || !strncmp(id, "draw.", 5);
}

/* The honest answer as an option value, or NULL with s_describe set when no
 * option says it. */
/* The consent questions a truthful operator answers "go" (HW-84: expander.go among them). */
static bool go_question(const char *id)
{
    return !strcmp(id, "discover.go") || !strcmp(id, "rgb.go") || !strcmp(id, "bl.pinned") || !strcmp(id, "expander.go");
}

/* A finger on the glass when asked: touch.hold, and i2c.touch before a scan (HW-80). */
static bool touch_question(const char *id)
{
    return !strcmp(id, "touch.hold") || !strcmp(id, "i2c.touch");
}

/* @req HW-92. The four bars' hues, left to right, as one of draw.bars's options. */
static const char *bars_seen(const scene_t *scene)
{
    static const char *const SEEN[][2] = {{"rgbw", "rgbw"}, {"bgrw", "bgrw"}, {"cpyk", "inverted"}, {"ypck", "inverted_bgr"}};
    char initials[5] = "";
    for (int bar = 0; bar < 4; bar++) {
        const char *hue = op_hue_name(world_glass_rgb(scene, scene->glass_w * (2 * bar + 1) / 8, scene->glass_h / 2));
        initials[bar] = !strcmp(hue, "black") ? 'k' : hue[0];
    }
    for (size_t row = 0; row < sizeof SEEN / sizeof SEEN[0]; row++) {
        if (!strcmp(initials, SEEN[row][0])) return SEEN[row][1];
    }
    return "garbled";
}

/* @req HW-136. A full-screen fill, as the colour a person would name for its hue. */
static const char *fill_seen(const scene_t *scene)
{
    const char *hue = op_hue_name(world_glass_rgb(scene, scene->glass_w / 2, scene->glass_h / 2));
    return !strcmp(hue, "purple") ? "magenta" : hue;
}

/* @req HW-92. Where the white square or squares sit, as a person names it. */
static const char *corner_seen(const char *id, const scene_t *scene)
{
    static const char *const CORNER[4] = {"tl", "tr", "bl", "br"};
    if (!strcmp(id, "draw.corners")) return scene->lit && square_at(scene, 0, 0xFFFFFF) && square_at(scene, 3, 0xFFFFFF) ? "both" : "cut";
    for (int corner = 0; corner < 4 && scene->lit; corner++) {
        if (square_at(scene, corner, 0xFFFFFF)) return CORNER[corner];
    }
    return "none";
}

/* @req WEB-111. How the white F stands on the glass, found by comparing the pixels with each way it can stand. */
static const char *letter_seen(const scene_t *scene)
{
    static const struct { const char *name; bool across, down; } STANDS[] = {
        {"ok", false, false}, {"mirror_x", true, false}, {"mirror_y", false, true}, {"upside_down", true, true}};
    int width = scene->glass_w, height = scene->glass_h;
    if (!scene->lit || scene->kind != G_PICTURE) return "none";
    for (size_t stand = 0; stand < sizeof STANDS / sizeof STANDS[0]; stand++) {
        bool same = true;
        for (int y = 2; same && y < height; y += 5) {
            for (int x = 2; same && x < width; x += 5) {
                bool white = !strcmp(op_hue_name(world_glass_rgb(scene, x, y)), "white");
                same = white == board_io_letter_covers(width, height, STANDS[stand].across ? width - 1 - x : x, STANDS[stand].down ? height - 1 - y : y);
            }
        }
        if (same) return STANDS[stand].name;
    }
    return "unknown";
}

/* @req HW-92. What a person says about a `draw` picture, from the glass. */
static const char *draw_answer(const char *id, const scene_t *scene)
{
    if (!strncmp(id, "draw.corner", 11)) return corner_seen(id, scene);
    if (!strcmp(id, "draw.blue") || !strcmp(id, "draw.red") || !strcmp(id, "draw.green") || !strcmp(id, "draw.white")) return fill_seen(scene);
    if (!strcmp(id, "draw.letter")) return letter_seen(scene);
    if (!scene->lit) return "dark";
    if (!strcmp(id, "draw.stripes")) return scene->kind == G_PICTURE ? "ok" : "garbled";
    if (!strcmp(id, "draw.stripes.at")) return "unknown";
    return bars_seen(scene);
}

/* @req HW-86. A blinking lamp or frame is lit; a lit screen that stays so is steady when the question promised a blink. */
static const char *lamp_answer(const char *question, const scene_t *scene)
{
    if (!scene->lit && !scene->lamp_toggled) return "dark";
    bool changed = scene->lamp_toggled || scene->frame_toggled;
    return changed || !strstr(question, "blinks") ? "lit" : "steady";
}

/* The answers one fact settles, or NULL. */
static const char *plain_answer(const char *id, const char *question, const scene_t *scene)
{
    if (!strncmp(id, "draw.", 5)) return draw_answer(id, scene);
    if (!strcmp(id, "board.marks")) return "done";
    if (!strcmp(id, "board.touch")) return T.has_touch ? "yes" : "no";
    if (touch_question(id)) return "ready";
    if (!strcmp(id, "board.panel_class")) return T.epaper ? "epaper" : "lcd";
    if (!strcmp(id, "lamp.lit")) return lamp_answer(question, scene);
    return go_question(id) ? "go" : NULL;
}

static const char *honest(const char *id, const char *q, const scene_t *s,
                          const probe_option_t *o, size_t n)
{
    bool came_on = !s_prev_lit && s->lit;
    bool went_dark = s_prev_lit && !s->lit && !s->lamp_toggled;
    s_describe[0] = '\0';
    const char *plain = plain_answer(id, q, s);
    if (plain) return plain;

    if (!strcmp(id, "bl.baseline")) {
        s_baseline_dark = !s->lit;
        return s->lit ? "lit" : "dark";
    }
    if (!strcmp(id, "bl.polarity") || !strcmp(id, "bl.glow")
        || !strcmp(id, "bl.confirm")) {
        if (s->lamp_toggled || (op_cfg.led_is_screen && s->led_toggled)) {
            return "blink";
        }
        if (s->lit && s_baseline_dark) {
            return "on";
        }
        return "none";
    }
    if (!strcmp(id, "bl.hold")) {
        if (!s->lit) return "dark";
        return (s->kind == G_PICTURE && bars_present(s)) ? "yes" : "lit";
    }
    if (!strcmp(id, "discover.saw")) {
        if (went_dark) return "dark";
        if (!s->lit) return "nothing";
        if (s->kind == G_PICTURE && bars_present(s)) return "bars";
        if (s->kind == G_TORN || s->kind == G_NOISE || s->kind == G_ALT_LINES
            || s->kind == G_ROLLING || s->kind == G_BAND || s->kind == G_FLICKER)
            return "colours";
        if (came_on) {
            snprintf(s_describe, sizeof s_describe, "the screen lit up, blank");
            return "backlight";
        }
        return "nothing";
    }
    if (!strcmp(id, "rgb.scan")) {
        if (!s->lit) return "nothing";
        switch (s->kind) {
        case G_SCAN_COLOURS: return "colours";
        case G_SCAN_BRIGHT: return "bright";
        case G_BAND: case G_ROLLING: case G_NOISE: case G_FLICKER:
        case G_ALT_LINES: case G_TORN: return "noise";
        default: return "nothing";
        }
    }
    if (!strcmp(id, "rgb.saw")) {
        if (went_dark) return "dark";
        if (!s->lit) return "nothing";
        if (came_on && (s->kind == G_UNCHANGED || s->kind == G_BLANK)) {
            snprintf(s_describe, sizeof s_describe, "the backlight came on, no picture");
            return find(o, n, "backlight") >= 0 ? "backlight" : "blank";
        }
        switch (s->kind) {
        case G_UNCHANGED: return "nothing";
        case G_BLANK: return "blank";
        case G_BAND: return "band";
        case G_ROLLING: return "rolling";
        case G_NOISE: return "noise";
        case G_FLICKER: return "flicker";
        case G_ALT_LINES: return "alt_lines";
        case G_TORN: return "torn";
        case G_PICTURE: {
            /* A full-width bar pattern hides a small offset: the 4848's
             * 13 px (2 mm) was answered "colours", then seen in the corner
             * squares (4848s040-purple-and-2mm-*.jsonl). */
            int lim = s->glass_w / 20;
            if (abs(s->dx) > lim || abs(s->dy) > s->glass_h / 20) return "shifted";
            if (!bars_present(s)) return "blank";
            return bars_right(s) ? "stripes" : "colours";
        }
        default: return "nothing";
        }
    }
    if (!strcmp(id, "rgb.colour")) {
        int i = strstr(q, "SECOND") ? 1 : strstr(q, "THIRD") ? 2 : 0;
        return op_hue_name(bar_rgb(s, i));
    }
    if (!strcmp(id, "rgb.colour.ok")) {
        return (s->kind == G_PICTURE && bars_right(s)) ? "yes" : "no";
    }
    if (!strcmp(id, "rescue.seen")) {
        if (came_on && !(s->kind == G_PICTURE && bars_present(s))) return "backlight";
        if (went_dark) return "flash";
        return (s->lit && s->kind == G_PICTURE && bars_present(s)) ? "yes" : "no";
    }
    if (!strcmp(id, "refine.red")) {
        if (!s->lit) {
            snprintf(s_describe, sizeof s_describe, "the screen is dark");
            return came_on ? "backlight" : NULL;
        }
        if (s->kind == G_BLANK || s->kind == G_BAND) return "white";
        if (s->kind == G_UNCHANGED) return "black";
        unsigned c = world_glass_rgb(s, s->glass_w / 2, s->glass_h / 2);
        const char *h = op_hue_name(c);
        if (!strcmp(h, "red")) return "red";
        if (!strcmp(h, "blue")) return brightness(c) >= 0.6 ? "blue" : "navy";
        if (!strcmp(h, "purple")) return "navy";
        if (!strcmp(h, "cyan")) return "cyan";
        if (!strcmp(h, "white")) return "white";
        if (!strcmp(h, "black")) return "black";
        snprintf(s_describe, sizeof s_describe, "the fill is %s", h);
        return NULL;
    }
    if (!strcmp(id, "refine.edges") || !strcmp(id, "refine.edges.again")) {
        if (!s->lit || s->kind != G_PICTURE) return "skip";
        bool tl = square_at(s, 0, 0xFFFFFF), br = square_at(s, 3, 0xFFFFFF);
        if (!tl || !br) return "cut";
        int lim = (int) (T.w > 0 ? T.w / 160 : 2);    /* about half a mm */
        if (abs(s->dx) <= lim && abs(s->dy) <= lim) return "both";
        if (abs(s->dx) >= abs(s->dy)) return s->dx > 0 ? "right" : "left";
        return s->dy > 0 ? "down" : "up";
    }
    if (!strcmp(id, "refine.mm")) {
        int mm = px_to_mm(abs(s->dx) >= abs(s->dy) ? s->dx : s->dy);
        static const int V[] = {1, 2, 3, 5, 8};
        static const char *N[] = {"1", "2", "3", "5", "8"};
        int best = 0;
        for (int i = 1; i < 5; i++) {
            if (abs(V[i] - mm) < abs(V[best] - mm)) best = i;
        }
        return N[best];
    }
    if (!strcmp(id, "panel.corner")) {
        if (!s->lit) return came_on ? "backlight" : "none";
        static const char *C[4] = {"tl", "tr", "bl", "br"};
        for (int c = 0; c < 4; c++) {
            if (square_at(s, c, 0xFFFFFF)) return C[c];
        }
        return "none";
    }
    if (!strcmp(id, "panel.shape")) {
        return s->kind == G_PICTURE ? "square" : "smear";
    }
    return colour_check_seen(id, s);
}

/* For calib.c: the honest answer to one recorded question, the lamp memory
 * carried from the previous one as in a run. */
const char *op_answer(const char *id, const char *q, const scene_t *s,
                      const void *opts, size_t n)
{
    const char *h = honest(id, q, s, (const probe_option_t *) opts, n);
    s_prev_lit = s->lit;
    return h ? h : "(none of the options)";
}

/* @req WEB-111. The hardware's side of an answer somebody else gave: a finger down, a consent recorded. */
void op_answered(const char *id, const char *value)
{
    world_set_touching(touch_question(id) && !strcmp(value, "ready"));
    world_consent(id, value);
}

void op_set_prev_lit(bool lit) { s_prev_lit = lit; }

const char *op_describe(void) { return s_describe; }

/* A plausible misreading: the next option that is an observation, not a
 * control (again, stop, the escape). */
static int wrong_of(const probe_option_t *o, size_t n, int right)
{
    for (size_t step = 1; step < n; step++) {
        int i = (int) ((right + step) % n);
        const char *v = o[i].value;
        if (strcmp(v, "again") && strcmp(v, "stop") && strcmp(v, "none_of_these")
            && strcmp(v, "skip")) {
            return i;
        }
    }
    return right;
}

static bool consent_question(const char *id)
{
    return go_question(id) || touch_question(id);
}

/* @req HW-98. What the board held when each question was put: a question must find an e-paper's pins let go. */
static char s_asked_state[1024];
static void note_asked(const char *id)
{
    char held[160];
    pins_held_text(held, sizeof held);
    snprintf(s_asked_state + strlen(s_asked_state), sizeof s_asked_state - strlen(s_asked_state), "%s:panel=%d:held=%s;", id, g_lcd.exists, held);
}

void asked_state_text(char *out, size_t size)
{
    snprintf(out, size, "%s", s_asked_state);
}

static void log_q(const char *id, const char *honest_v, const char *given,
                  int flags, const scene_t *s)
{
    if (op_log.n < OP_LOG_MAX) {
        op_q_t *e = &op_log.q[op_log.n];
        snprintf(e->id, sizeof e->id, "%s", id);
        snprintf(e->honest, sizeof e->honest, "%s", honest_v ? honest_v : "?");
        snprintf(e->given, sizeof e->given, "%s", given);
        e->flags = flags;
        e->kind = s ? (int) s->kind : -1;
        e->lit = s ? s->lit : false;
    }
    note_asked(id);
    op_log.n++;
}

/* No answer at all: the probe's timeout passes. */
static int no_answer(const char *id, const char *h, int flags, const scene_t *s,
                     int timeout_ms, int k)
{
    sim_advance_us((uint64_t) timeout_ms * 1000u);
    log_q(id, h, "(timeout)", flags | OPF_INJECTED, s);
    probe_emitf("{\"t\":\"answer\",\"id\":\"%s\",\"value\":null,"
                "\"sim\":\"injected timeout\"}", id);
    op_log.injected_at = k;
    s_prev = *s; s_have_prev = true; s_prev_lit = s->lit;
    return -1;
}

static bool is_control(const char *v)
{
    return !strcmp(v, "again") || !strcmp(v, "stop") || !strcmp(v, "none_of_these");
}

/* OP_PICK: question k answered op_cfg.pick, and - the answer being a
 * perception - again while the probe asks about the same state (coverage.c
 * does the same). The index to give, or OP_HOOK_TIMEOUT. */
static int picked(const char *id, const char *q, const probe_option_t *o, size_t n,
                  int idx, int *flags, int k)
{
    static uint64_t pick_sig;
    int p = find(o, n, op_cfg.pick);
    if (op_cfg.k >= 0 && op_cfg.k < k) {
        bool same = p >= 0 && !is_control(op_cfg.pick)
                    && op_state_sig(id, q, o, n) == pick_sig;
        op_cfg.k = same ? k : -1;
        *flags |= same ? OPF_INJECTED : 0;
        return same ? p : idx;
    }
    if (op_cfg.k != k) {
        return idx;
    }
    pick_sig = op_state_sig(id, q, o, n);
    bool none = p < 0 && !strcmp(op_cfg.pick, "(timeout)");
    if (p < 0 && !none) {
        op_cfg.k++;                          /* not offered here: the next question */
        return idx;
    }
    *flags |= OPF_INJECTED;
    op_log.injected_at = k;
    return none ? OP_HOOK_TIMEOUT : p;
}

/* A stale look is marked; an operator script, then coverage.c's hook, may
 * replace the answer. */
static int scripted(const char *id, const char *q, const probe_option_t *o, size_t n,
                    const char *h, int idx, int *flags, int k)
{
    if (op_cfg.mode == OP_STALE && op_cfg.k == k) {
        *flags |= OPF_INJECTED;              /* the answer was about the last look */
        op_log.injected_at = k;
    }
    if (op_cfg.mode == OP_PICK) {
        idx = picked(id, q, o, n, idx, flags, k);
    }
    if (op_ask_hook && idx != OP_HOOK_TIMEOUT) {
        int g = op_ask_hook(id, q, o, n, h, idx, *flags, k);
        *flags |= g != idx ? OPF_INJECTED : 0;
        idx = g;
    }
    return idx;
}

int sim_op_ask(const char *id, const char *question, int ui, const void *vopts,
               size_t n, int timeout_ms)
{
    (void) ui;
    const probe_option_t *o = vopts;
    int k = op_log.n;
    snprintf(op_log.last_id, sizeof op_log.last_id, "%s", id);
    if (k >= OP_RUNAWAY && op_on_runaway) {
        op_on_runaway();             /* no person answers this many: a loop */
    }
    world_set_touching(false);

    scene_t s;
    memset(&s, 0, sizeof(s));
    bool glass = is_glass_question(id);
    s = world_look(glass ? 2000 : 300);
    s_cur = s;
    const scene_t *seen = &s;
    if (op_cfg.mode == OP_STALE && op_cfg.k == k && s_have_prev) {
        seen = &s_prev;                      /* answers about the last look */
    }

    const char *h = honest(id, question, seen, o, n);
    int idx = h ? find(o, n, h) : -1;
    int flags = 0;
    if (idx < 0) {
        flags |= OPF_UNREP;
        op_log.unrep++;
        if (!s_describe[0]) {
            snprintf(s_describe, sizeof s_describe, "%s (not an option here)",
                     h ? h : "?");
        }
        idx = find(o, n, "none_of_these");
        if (idx < 0) {
            /* No escape (a list at PL_ASK_MAX_OPTIONS): rule 2 in its pure form -
             * the answer goes somewhere anyway. Logged as forced. */
            flags |= OPF_FORCED;
            idx = 0;
        }
    }

    if (op_cfg.k == k && op_cfg.mode != OP_TRUTHFUL && op_cfg.mode != OP_STALE) {
        if (op_cfg.mode == OP_TIMEOUT) {
            return no_answer(id, h, flags, &s, timeout_ms, k);
        }
        if (op_cfg.mode == OP_AGAIN) {
            int a = find(o, n, "again");
            if (a >= 0) {
                idx = a;
                flags |= OPF_INJECTED;
                op_log.injected_at = k;
                op_cfg.k = -1;               /* once */
            } else {
                op_cfg.k++;                  /* no "again" here: try the next one */
            }
        }
        if (op_cfg.mode == OP_WRONG) {
            if (consent_question(id) || n < 2) {
                op_cfg.k++;                  /* a decline is not a misreading */
            } else {
                int w = wrong_of(o, n, idx);
                if (w != idx) {
                    idx = w;
                    flags |= OPF_INJECTED;
                    op_log.injected_at = k;
                } else {
                    op_cfg.k++;
                }
            }
        }
    }
    idx = scripted(id, question, o, n, h, idx, &flags, k);
    if (idx == OP_HOOK_TIMEOUT) {
        return no_answer(id, h, flags, &s, timeout_ms, k);
    }
    if (!strcmp(o[idx].value, "ready") && touch_question(id)) {
        world_set_touching(true);
    }
    world_consent(id, o[idx].value);
    log_q(id, h, o[idx].value, flags, &s);
    char vals[400] = "";
    for (size_t i = 0; i < n; i++) {
        size_t l = strlen(vals);
        snprintf(vals + l, sizeof vals - l, "%s%s", i ? "," : "", o[i].value);
    }
    probe_emitf("{\"t\":\"ask\",\"id\":\"%s\",\"sim_k\":%d,\"opts\":\"%s\"%s}",
                id, k, vals, probe_ask_box_member());
    probe_emitf("{\"t\":\"answer\",\"id\":\"%s\",\"value\":\"%s\",\"honest\":"
                "\"%s\",\"sim\":\"%s%s%s\"}", id, o[idx].value, h ? h : "",
                (flags & OPF_UNREP) ? "unrepresentable " : "",
                (flags & OPF_INJECTED) ? "injected " : "",
                (flags & OPF_FORCED) ? "forced" : "");
    s_prev = s;
    s_have_prev = true;
    s_prev_lit = s.lit;
    return idx;
}

/* ---- free text ------------------------------------------------------------- */
bool sim_op_line(char *out, size_t n)
{
    const char *v = "";
    if (!strcmp(s_text_id, "rgb.size")) {
        v = op_cfg.no_box_size ? "" : (T.box_size ? T.box_size : "");
    } else if (strstr(s_text_id, ".describe")) {
        v = s_describe[0] ? s_describe : "something the options do not say";
    }
    if (op_cfg.mode == OP_PICK && op_cfg.k == op_log.n && !strncmp(op_cfg.pick, "text=", 5)) {
        v = op_cfg.pick + 5;                 /* an operator script types this */
        op_log.injected_at = op_log.n;
    }
    snprintf(out, n, "%s", v);
    if (op_line_hook) {
        op_line_hook(s_text_id, out, n);
    }
    log_q(s_text_id, v, out, OPF_TEXT, NULL);
    return true;
}

/* @req HW-107. SIM_TYPED_AT_MS=T: from T ms on, one empty line is waiting at the console. */
bool sim_op_stale_line(char *out, size_t n)
{
    static bool typed;
    const char *at = getenv("SIM_TYPED_AT_MS");
    if (typed || !at || sim_now_us() < (uint64_t) atoi(at) * 1000u) {
        return false;
    }
    typed = true;
    snprintf(out, n, "%s", "");
    return true;
}

/* ---- the transcript ---------------------------------------------------------- */
#define TX_MAX (512 * 1024)
static char *s_tx;
static size_t s_tx_len;

const char *op_transcript(void) { return s_tx ? s_tx : ""; }

void sim_op_sink(const char *line)
{
    if (!s_tx) {
        s_tx = malloc(TX_MAX);
        s_tx[0] = '\0';
    }
    size_t l = strlen(line);
    if (s_tx_len + l + 2 < TX_MAX) {
        memcpy(s_tx + s_tx_len, line, l);
        s_tx_len += l;
        s_tx[s_tx_len++] = '\n';
        s_tx[s_tx_len] = '\0';
    } else {
        op_log.tx_truncated = true;
    }
    if (!strncmp(line, "{\"t\":\"ask\",\"id\":\"", 17) && strstr(line, "\"ui\":\"text\"")) {
        const char *p = line + 17;
        size_t i = 0;
        while (p[i] && p[i] != '"' && i < sizeof(s_text_id) - 1) {
            s_text_id[i] = p[i];
            i++;
        }
        s_text_id[i] = '\0';
    }
    /* Stage 7 asks for taps on coloured squares: put a finger where the
     * square actually is on the glass. */
    static const struct { const char *word; unsigned rgb; } TAP[] = {
        {"tap the GREEN", 0x00FF00}, {"tap the BLUE", 0x0000FF},
        {"tap the YELLOW", 0xFFFF00},
    };
    for (size_t t = 0; t < sizeof(TAP) / sizeof(TAP[0]); t++) {
        if (strstr(line, TAP[t].word)) {
            scene_t s = world_look(200);
            for (int c = 0; c < 4; c++) {
                if (square_at(&s, c, TAP[t].rgb)) {
                    world_set_tap((c & 1) ? s.glass_w - 24 : 24,
                                  (c & 2) ? s.glass_h - 24 : 24);
                }
            }
        }
    }
}

void op_reset(void)
{
    memset(&op_log, 0, sizeof(op_log));
    op_log.injected_at = -1;
    s_have_prev = false;
    s_prev_lit = world_look(0).lit;
    s_baseline_dark = true;
    s_text_id[0] = '\0';
    s_tx_len = 0;
    if (s_tx) {
        s_tx[0] = '\0';
    }
}
