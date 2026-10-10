/* calib: the world model and the operator against what people actually
 * answered. calib.py turns every recorded run into frames (the question, the
 * answer given, and what the probe was driving); each frame is set up on the
 * truth for that board, looked at, answered by the operator, and compared.
 *
 *   backtest calib FRAMES.tsv REPORT-FRAGMENT.md
 *
 * A mismatch is a model bug or a case the model cannot express. It is listed,
 * never tuned away. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "backtest.h"
#include "board_profiles.h"
#include "probe.h"
#include "tables.h"
#include "truths.h"

bool truth_by_id(const char *id, truth_t *out);

/* ---- the board behind each recorded run -------------------------------- */
typedef struct {
    const char *file;
    const char *hyp;          /* names the truth variant */
    const char *why;
    const char *assume;       /* state the fixture omits, stated: "verdict=PIN:LEVEL" */
} which_t;

static const which_t WHICH[] = {
    {"4848s040-purple-and-2mm-corrected.jsonl", "4848/retained",
     "esp32-4848s040c; the ST7701 is taken to hold an init from the firmware it ran before "
     "(the recorded colours on a map that sent none need it). The fixture omits the "
     "backlight and timing lines; colours were seen, so the lamp (GPIO 38) is taken as "
     "held, and the timing as the board file's (the fixture's own final config is it, "
     "less the 13 px)",
     "verdict=38:1;timing=480,480,8,50,10,8,20,10,12500000,0,0,0,0"},
    {"4848s040-purple-and-2mm-reported.jsonl", "4848/retained", "as above",
     "verdict=38:1;timing=480,480,8,50,10,8,20,10,12500000,0,0,0,0"},
    {"dlc35010r-backlight-deadend.jsonl", "dlc35010r", "the dlc35010r board file"},
    {"dlc35010r-success.jsonl", "dlc35010r", "the dlc35010r board file"},
    {"esp32-4827s043-band-ranking.jsonl", "band/H1",
     "H1: a 4.3\" 480x272 TCON wired as esp32_4827s043 but pclk 0 and DE/VSYNC exchanged"},
    {"esp32-4827s043-band-ranking.jsonl", "band/H2",
     "H2: an Elecrow 5\" WZ8048C050 (800x480, pclk 0, de 40, vsync 41), same colour order"},
    {"esp32-4827s043c-alt-lines-and-stale-answer.jsonl", "4827s043c/edge",
     "esp32_4827s043c, a glass that samples on the other clock edge"},
    {"nm-epd-420-epaper-searched-anyway.jsonl", "nm-epd-420", "the nm-epd-420 board file"},
    {"nm-epd-420-epaper-skips-backlight.jsonl", "nm-epd-420", "the nm-epd-420 board file"},
    {"nm-epd-420-named-then-discarded.jsonl", "nm-epd-420", "the nm-epd-420 board file"},
    {"panel-class-asked-too-late.jsonl", "", "constructed; no board behind it"},
    {"panel-class-lcd-still-searches.jsonl", "", "constructed; no board behind it"},
    {"panel-class-timeout-unchanged.jsonl", "", "constructed; no board behind it"},
    {"ttgo-t4-flash-then-dark.jsonl", "ttgo",
     "tft_espi_setup22_ttgo_t4_v1_3 with the pins ttgo-t4-led-not-backlight.jsonl measured"},
    {"ttgo-t4-led-not-backlight.jsonl", "ttgo", "as above"},
    {"ttgo-t4-led-not-backlight.jsonl", "ttgo/led", "as above, the operator counting the module LED"},
    {"zx2d10ge10r-st7701-never-initialised.jsonl", "zx2d10ge10r",
     "zx2d10ge10r_v4848 (corpus), no init retained"},
};
#define NWHICH ((int) (sizeof(WHICH) / sizeof(WHICH[0])))

static bool build_truth(const char *hyp, truth_t *t, bool *led_op)
{
    *led_op = false;
    if (!strcmp(hyp, "4848/retained")) {
        if (!truth_by_id("esp32-4848s040c", t)) return false;
        t->init_retained = true;
        return true;
    }
    if (!strcmp(hyp, "dlc35010r") || !strcmp(hyp, "nm-epd-420")) {
        return truth_by_id(hyp, t);
    }
    if (!strcmp(hyp, "band/H1") || !strcmp(hyp, "band/H2")) {
        bool h1 = !strcmp(hyp, "band/H1");
        if (!truth_from_candidate(rom_candidate(h1 ? "esp32_4827s043" : "wz8048c050"),
                                  PR_BL_PINNED, t)) return false;
        if (h1) {
            t->sig[3] = 0;
            t->sig[0] = 41;
            t->sig[1] = 40;
        }
        t->rgb_inputs_float = true;
        t->bl_pin = 2;
        t->bl_role = PR_BL_PINNED;
        t->t_sda = 19; t->t_scl = 20; t->t_addr = 0x5D;
        t->has_touch = true;
        return true;
    }
    if (!strcmp(hyp, "4827s043c/edge")) {
        if (!truth_from_candidate(rom_candidate("esp32_4827s043c"), PR_BL_PINNED, t)) return false;
        t->edge_sensitive = true;
        t->pclk_neg = !t->pclk_neg;        /* the seed's edge is the wrong one */
        t->bl_pin = 2;
        return true;
    }
    if (!strncmp(hyp, "ttgo", 4)) {
        if (!truth_from_candidate(rom_candidate("tft_espi_setup22_ttgo_t4_v1_3"),
                                  PR_BL_GATE, t)) return false;
        t->chip = PL_CHIP_ESP32;
        t->n_extra = 0;
        /* ttgo-t4-led-not-backlight.jsonl's own readings. */
        static const struct { int g; pin_role_t r; } X[] = {
            {26, PR_DIVIDER}, {25, PR_PULLUP}, {13, PR_PULLUP}, {14, PR_PULLUP},
            {12, PR_BUS}, {0, PR_BL_GATE},
        };
        for (size_t i = 0; i < sizeof(X) / sizeof(X[0]); i++) {
            t->extra[t->n_extra].gpio = X[i].g;
            t->extra[t->n_extra++].role = X[i].r;
        }
        t->led_pin = 2;
        t->has_touch = true;
        *led_op = !strcmp(hyp, "ttgo/led");
        return true;
    }
    if (!strcmp(hyp, "zx2d10ge10r")) {
        return truth_from_candidate(rom_candidate("zx2d10ge10r_v4848"), PR_BL_GATE, t);
    }
    return false;
}

/* ---- options as this build offers them, per question id ----------------- */
static int opts_for(const char *qid, probe_option_t *o)
{
    int n = 0;
#define O(v) do { o[n].value = (v); o[n].label = (v); n++; } while (0)
    if (!strncmp(qid, "bl.", 3) && strcmp(qid, "bl.baseline") && strcmp(qid, "bl.hold")
        && strcmp(qid, "bl.pinned")) {
        O("blink"); O("none"); O("on"); O("again"); O("stop");
    } else if (!strcmp(qid, "bl.baseline")) {
        O("lit"); O("dark"); O("tell"); O("stop");
    } else if (!strcmp(qid, "discover.saw")) {
        O("bars"); O("colours"); O("flash"); O("nothing"); O("again"); O("stop");
        O("dark"); O("backlight");
    } else if (!strcmp(qid, "rgb.saw")) {
        for (int i = 0; i < PL_RGB_SAW_N; i++) O(pl_rgb_saw_value(i));
    } else if (!strcmp(qid, "rgb.scan")) {
        for (int i = 0; i < PL_RGB_SCAN_N; i++) O(pl_rgb_scan_value(i));
    } else if (!strcmp(qid, "rgb.colour")) {
        for (int h = 0; h < PL_HUE_N; h++) O(pl_hue_value(h));
    } else if (!strcmp(qid, "rgb.colour.ok")) {
        O("yes"); O("no"); O("stop");
    } else if (!strcmp(qid, "refine.red")) {
        O("red"); O("blue"); O("cyan"); O("navy"); O("white"); O("black"); O("again");
        O("stop"); O("backlight");
    } else if (!strncmp(qid, "refine.edges", 12)) {
        O("both"); O("right"); O("left"); O("down"); O("up"); O("cut"); O("skip");
    } else if (!strcmp(qid, "refine.mm")) {
        O("1"); O("2"); O("3"); O("5"); O("8");
    } else if (!strcmp(qid, "panel.corner")) {
        O("tl"); O("tr"); O("bl"); O("br"); O("none"); O("backlight");
    } else if (!strcmp(qid, "rescue.seen")) {
        O("yes"); O("flash"); O("no"); O("again"); O("stop"); O("backlight");
    }
#undef O
    return n;
}

/* Why a replayed answer differs, where that is known. Written after looking
 * at each mismatch; none of them changed the model. */
static const struct { const char *file, *qid, *rec, *why; } REASON[] = {
    {"dlc35010r-backlight-deadend.jsonl", "bl.", "was",
     "operator error the probe already knows about: logic.h (pl_bisect_t) records this "
     "\"blinked, but it is dark now\" on a group without GPIO 46 as the answer that lost the run"},
    {"dlc35010r-success.jsonl", "bl.glow", "was", "as in the dead-end run, same operator"},
    {"dlc35010r-success.jsonl", "panel.corner", "br",
     "the map's mirror flags of that day are not in the transcript; the dlc35010r board file "
     "was corrected from this very run"},
    {"esp32-4827s043-band-ranking.jsonl", "rgb.saw", "shifted",
     "MODEL: 480x480 timing on a 480-wide glass with DE/VSYNC right showed a shifted picture; "
     "the model's 'wrong size is a band' rule (PROBING.md 6.2, measured with a wrong h_res) "
     "does not separate a v_res-only error"},
    {"esp32-4827s043-band-ranking.jsonl", "refine.red", "black", "same root as the shifted answers"},
    {"esp32-4827s043-band-ranking.jsonl", "rgb.saw", "band",
     "H2 predicts a clean picture at 800x480 here; the person saw a band - H2 is refuted"},
    {"ttgo-t4-flash-then-dark.jsonl", "", "",
     "the build of that day let the lamp go dark after the draw (the fixture's note); the "
     "transcript does not carry when, and this build holds the map's lamp"},
    {"ttgo-t4-led-not-backlight.jsonl", "bl.", "",
     "the person counted the module LED on GPIO 2 as the screen (the fixture's note); the "
     "LED-counting operator below reproduces every answer"},
};

static const char *reason(const char *file, const char *qid, const char *rec)
{
    for (size_t i = 0; i < sizeof(REASON) / sizeof(REASON[0]); i++) {
        if (!strcmp(REASON[i].file, file) && !strncmp(qid, REASON[i].qid, strlen(REASON[i].qid))
            && (!REASON[i].rec[0] || !strcmp(REASON[i].rec, rec))) {
            return REASON[i].why;
        }
    }
    return "not explained";
}

/* Answers the vocabulary has since renamed, compared as the same claim. */
static bool same_answer(const char *qid, const char *rec, const char *op)
{
    if (!strcmp(rec, op)) return true;
    /* The old refine.edges asked "do they reach the edges?" - gap was any
     * offset. */
    if (!strncmp(qid, "refine.edges", 12) && !strcmp(rec, "gap")) {
        return !strcmp(op, "right") || !strcmp(op, "left") || !strcmp(op, "up")
            || !strcmp(op, "down");
    }
    if (!strncmp(qid, "bl.", 3)) {
        bool rp = !strcmp(rec, "blink") || !strcmp(rec, "was") || !strcmp(rec, "on");
        bool op_p = !strcmp(op, "blink") || !strcmp(op, "on");
        return rp == op_p && (rp || !strcmp(rec, "none"));
    }
    return false;
}

/* ---- set the hardware to one frame ---------------------------------------- */
static int parse_ints(const char *s, int *out, int max)
{
    int n = 0;
    while (s && *s && n < max) {
        char *end;
        long v = strtol(s, &end, 10);
        if (end == s) break;
        out[n++] = (int) v;
        s = (*end == ',') ? end + 1 : end;
        if (*end != ',') break;
    }
    return n;
}

static const char *field(const char *state, const char *key, char *buf, size_t n)
{
    char k[24];
    snprintf(k, sizeof k, "%s=", key);
    const char *p = state;
    while ((p = strstr(p, k))) {
        if (p == state || p[-1] == ';') {
            p += strlen(k);
            size_t i = 0;
            while (p[i] && p[i] != ';' && i < n - 1) {
                buf[i] = p[i];
                i++;
            }
            buf[i] = '\0';
            return buf;
        }
        p++;
    }
    return NULL;
}

static struct { int pins[24]; int n, level; } s_blink;
static struct { int up[24], dn[24], drv[4]; int nu, nd, nv; } s_pull;

static void blink_fiber(void *arg)
{
    (void) arg;
    bool on = false;
    for (;;) {
        on = !on;
        for (int i = 0; i < s_blink.n; i++) {
            int g = s_blink.pins[i];
            g_gpio.mode[g] = on ? GM_OUTPUT : GM_INPUT;
            g_gpio.out[g] = s_blink.level;
            world_gpio_written(g);
        }
        vTaskDelay(400);
    }
}

static void pull_fiber(void *arg)
{
    (void) arg;
    bool phase = false;
    for (;;) {
        phase = !phase;
        for (int i = 0; i < s_pull.nu; i++) {
            g_gpio.mode[s_pull.up[i]] = GM_INPUT;
            g_gpio.pull[s_pull.up[i]] = phase ? GP_UP : GP_DOWN;
        }
        for (int i = 0; i < s_pull.nd; i++) {
            g_gpio.mode[s_pull.dn[i]] = GM_INPUT;
            g_gpio.pull[s_pull.dn[i]] = phase ? GP_DOWN : GP_UP;
        }
        for (int i = 0; i < s_pull.nv; i++) {
            int g = s_pull.drv[i];
            g_gpio.mode[g] = GM_OUTPUT;
            bool in_up = false;
            for (int k = 0; k < s_pull.nu; k++) in_up |= s_pull.up[k] == g;
            g_gpio.out[g] = (in_up == phase);
        }
        vTaskDelay(450);
    }
}

static void draw(const char *pattern, int w, int h)
{
    if (!g_lcd.fb) return;
    static const uint16_t BAR[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    for (int y = 0; y < g_lcd.fbh; y++) {
        for (int x = 0; x < g_lcd.fbw; x++) {
            uint16_t v = 0;
            if (!strcmp(pattern, "bars") && x < w && y < h) v = BAR[(x * 4) / w];
            else if (!strcmp(pattern, "red") && x < w && y < h) v = 0xF800;
            else if (!strcmp(pattern, "corners") || !strcmp(pattern, "tl")) {
                bool tl = x < 48 && y < 48;
                bool br = x >= w - 48 && x < w && y >= h - 48 && y < h;
                v = (tl || (br && !strcmp(pattern, "corners"))) ? 0xFFFF : 0;
            }
            g_lcd.fb[(size_t) y * (size_t) g_lcd.fbw + (size_t) x] = v;
        }
    }
}

static void set_frame(const char *state, const char *assume)
{
    char buf[512];
    int v[40];
    char merged[1400];
    if (assume && assume[0] && !strstr(state, "verdict=") && !strstr(state, "timing=")) {
        snprintf(merged, sizeof merged, "%s;%s", state, assume);
        state = merged;
    }
    int verdict_pin = -1, verdict_level = 1;
    if (field(state, "verdict", buf, sizeof buf)) {
        int n = parse_ints(buf, v, 2);
        if (n >= 1) verdict_pin = v[0];
        const char *c = strchr(buf, ':');
        if (c) verdict_level = atoi(c + 1);
        if (verdict_pin >= 0) {
            g_gpio.mode[verdict_pin] = GM_OUTPUT;
            g_gpio.out[verdict_pin] = verdict_level;
        }
    }
    if (field(state, "blink", buf, sizeof buf)) {
        s_blink.n = parse_ints(buf, s_blink.pins, 24);
        const char *c = strchr(buf, ':');
        s_blink.level = c ? atoi(c + 1) : 1;
        xTaskCreate(blink_fiber, "calib_blink", 0, NULL, 3, NULL);
    }
    if (field(state, "pull", buf, sizeof buf)) {
        char *up = strstr(buf, "up:"), *dn = strstr(buf, "down:"), *dv = strstr(buf, "driven:");
        s_pull.nu = up ? parse_ints(up + 3, s_pull.up, 24) : 0;
        s_pull.nd = dn ? parse_ints(dn + 5, s_pull.dn, 24) : 0;
        s_pull.nv = dv ? parse_ints(dv + 7, s_pull.drv, 4) : 0;
        xTaskCreate(pull_fiber, "calib_pull", 0, NULL, 3, NULL);
    }
    /* The panel: a roles line, or an older run's bare board id. */
    int bus = 0, sig[8], data[16], nd = 0, w = 0, hh = 0;
    for (int i = 0; i < 8; i++) sig[i] = -1;
    for (int i = 0; i < 16; i++) data[i] = -1;
    const char *ctrl = "unknown";
    char cand[64] = "";
    field(state, "cand", cand, sizeof cand);
    const probe_candidate_t *cc = cand[0] ? rom_candidate(cand) : NULL;
    if (field(state, "roles", buf, sizeof buf)) {
        bus = !strncmp(buf, "rgb", 3) ? BUS_RGB : !strncmp(buf, "spi", 3) ? BUS_SPI : BUS_I80;
        char *a = strchr(buf, '|');
        char *b = a ? strchr(a + 1, '|') : NULL;
        if (a) parse_ints(a + 1, sig, 8);
        if (b) nd = parse_ints(b + 1, data, 16);
        if (cc) { ctrl = cc->controller; w = cc->width; hh = cc->height; }
    } else if (field(state, "panel", buf, sizeof buf)) {
        const probe_candidate_t *pc = rom_candidate(buf);
        if (pc) {
            bus = pc->bus;
            for (int i = 0; i < 8; i++) sig[i] = pc->sig[i];
            for (int i = 0; i < 16; i++) data[i] = pc->data[i];
            nd = pc->data_width;
            ctrl = pc->controller;
            w = pc->width; hh = pc->height;
        }
    }
    /* What the glass looked like before this trial: the lamp the run held. */
    op_set_prev_lit(world_look(0).lit);
    if (!bus) {
        return;
    }
    int bl = sig[pl_backlight_slot((pl_bus_t) bus)];
    if (verdict_pin < 0 && bl >= 0 && bl <= 48) {      /* panel_now_up's backlight() */
        g_gpio.mode[bl] = GM_OUTPUT;
        g_gpio.out[bl] = 1;
    }
    g_lcd.bus = bus;
    g_lcd.exists = true;
    char fix[160] = "";
    field(state, "fix", fix, sizeof fix);
    if (bus == BUS_RGB) {
        g_lcd.de = sig[0]; g_lcd.vsync = sig[1]; g_lcd.hsync = sig[2]; g_lcd.pclk = sig[3];
        for (int i = 0; i < 16; i++) g_lcd.rgb_data[i] = i < nd ? data[i] : -1;
        pl_rgb_timing_t t;
        memset(&t, 0, sizeof t);
        if (field(state, "timing", buf, sizeof buf) && parse_ints(buf, v, 13) == 13) {
            t.h_res = v[0]; t.v_res = v[1]; t.hsync_pulse_width = v[2];
            t.hsync_back_porch = v[3]; t.hsync_front_porch = v[4];
            t.vsync_pulse_width = v[5]; t.vsync_back_porch = v[6];
            t.vsync_front_porch = v[7]; t.pclk_hz = v[8]; t.hsync_idle_low = v[9];
            t.vsync_idle_low = v[10]; t.de_idle_high = v[11]; t.pclk_active_neg = v[12];
        } else {
            (void) pl_rgb_timing(w > 0 ? w : T.w, hh > 0 ? hh : T.h, &t);
        }
        if (strstr(fix, "edge")) t.pclk_active_neg = !t.pclk_active_neg;
        const char *dxs = strstr(fix, "dx");
        if (dxs) (void) pl_rgb_shift(&t, atoi(dxs + 2), 0);
        g_lcd.t = t;
        g_lcd.fbw = t.h_res > 0 ? t.h_res : 1;
        g_lcd.fbh = t.v_res > 0 ? t.v_res : 1;
        w = g_lcd.fbw; hh = g_lcd.fbh;
        int ip[3];
        if (field(state, "init", buf, sizeof buf) && parse_ints(buf, ip, 3) == 3
            && ip[0] == T.init_spi[0] && ip[1] == T.init_spi[1] && ip[2] == T.init_spi[2]) {
            world_force_ctrl_init(true);
        }
    } else {
        if (bus == BUS_SPI) {
            g_lcd.sck = sig[0]; g_lcd.mosi = sig[1]; g_lcd.cs = sig[3]; g_lcd.dc = sig[4];
            g_lcd.rst = sig[5];
        } else {
            g_lcd.wr = sig[0]; g_lcd.dc = sig[2]; g_lcd.cs = sig[3]; g_lcd.rst = sig[4];
            if (sig[1] >= 0) { g_gpio.mode[sig[1]] = GM_OUTPUT; g_gpio.out[sig[1]] = 1; }
            g_lcd.bus_width = nd;
            for (int i = 0; i < 24; i++) g_lcd.data[i] = i < nd ? data[i] : -1;
        }
        static const struct { const char *k; int d; } D[] = {
            {"7789", DRV_7789}, {"7796", DRV_7796}, {"9A01", DRV_9A01},
            {"9341", DRV_9341}, {"9342", DRV_9341}, {"9488", DRV_9488},
        };
        g_lcd.driver = bus == BUS_SPI ? DRV_7789 : DRV_9488;
        for (size_t i = 0; i < sizeof(D) / sizeof(D[0]); i++) {
            if (ctrl && strstr(ctrl, D[i].k)) g_lcd.driver = D[i].d;
        }
        g_lcd.bgr = strstr(fix, "bgr") != NULL;
        g_lcd.disp_on = true;
        g_lcd.swap_xy = cc ? cc->swap_xy : T.swap_xy;
        g_lcd.mirror_x = cc ? cc->mirror_x : T.mirror_x;
        g_lcd.mirror_y = cc ? cc->mirror_y : T.mirror_y;
        g_lcd.fbw = 1024;
        g_lcd.fbh = 1024;
        if (w <= 0) w = 240;
        if (hh <= 0) hh = 240;
    }
    g_lcd.fb = calloc((size_t) g_lcd.fbw * (size_t) g_lcd.fbh, sizeof(uint16_t));
    g_lcd.started = true;
    world_lcd_started();
    char pattern[24] = "lamp";
    field(state, "pattern", pattern, sizeof pattern);
    draw(pattern, w, hh);
}

/* ---- one recorded run, in a child ---------------------------------------- */
typedef struct {
    int frames, matched, skipped;
    char lines[20000];
} calib_out_t;

static void replay(const which_t *wh, char (*rows)[1024], int nrows, calib_out_t *out)
{
    truth_t t;
    bool led = false;
    memset(out, 0, sizeof(*out));
    if (!build_truth(wh->hyp, &t, &led)) {
        snprintf(out->lines, sizeof out->lines, "no truth built for %s\n", wh->hyp);
        return;
    }
    world_reset(&t);
    op_cfg.led_is_screen = led;
    op_set_prev_lit(false);
    for (int r = 0; r < nrows; r++) {
        char *f[6];
        char row[1024];
        snprintf(row, sizeof row, "%s", rows[r]);
        int nf = 0;
        for (char *p = row; nf < 6 && p; nf++) {
            f[nf] = p;
            p = strchr(p, '\t');
            if (p) *p++ = '\0';
        }
        if (nf < 6) continue;
        const char *qid = f[3], *rec = f[4], *state = f[5];
        probe_option_t o[24];
        int n = opts_for(qid, o);
        size_t l = strlen(out->lines);
        if (!n || !strcmp(rec, "null") || !strcmp(rec, "none_of_these")
            || !strcmp(rec, "worse") || !strcmp(rec, "better") || !strcmp(rec, "again")) {
            out->skipped++;
            snprintf(out->lines + l, sizeof out->lines - l,
                     "| | %s | %s | (not replayed: %s) | |\n", qid, rec,
                     !n ? "a fact or consent question, nothing on the glass"
                        : !strcmp(rec, "null") ? "timed out"
                        : "a relative or escape answer the model has no scene for");
            continue;
        }
        sim_kill_tasks();
        world_reset(&t);
        set_frame(state, wh->assume);
        scene_t s = world_look(2000);
        const char *q = strstr(state, "pattern=bars") && !strcmp(qid, "rgb.colour")
                        ? "LEFTMOST" : "";
        const char *ans = op_answer(qid, q, &s, o, (size_t) n);
        bool ok = same_answer(qid, rec, ans);
        out->frames++;
        out->matched += ok;
        snprintf(out->lines + l, sizeof out->lines - l, "| %s | %s | %s | %s | %s |\n",
                 ok ? "ok" : "**MISMATCH**", qid, rec, ans,
                 ok ? "" : reason(wh->file, qid, rec));
    }
}

int calib(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "calib FRAMES.tsv FRAGMENT.md\n");
        return 2;
    }
    FILE *in = fopen(argv[0], "r");
    if (!in) {
        perror(argv[0]);
        return 2;
    }
    static char rows[2000][1024];
    int nrows = 0;
    while (nrows < 2000 && fgets(rows[nrows], sizeof rows[0], in)) {
        rows[nrows][strcspn(rows[nrows], "\n")] = '\0';
        nrows++;
    }
    fclose(in);
    FILE *out = fopen(argv[1], "w");
    if (!out) {
        perror(argv[1]);
        return 2;
    }
    tables_reset();
    fprintf(out, "\n## Calibration against the recorded runs\n\n"
                 "Every answer in `probe/test/runs/*.jsonl` that is about the glass, replayed: "
                 "the state the transcript says the probe was driving is set on the board "
                 "named below, the world model is looked at for two seconds, and the operator "
                 "answers. Old vocabulary is compared as the same claim (`was` = `blink`). "
                 "Fact and consent answers, timeouts, `again`, the relative `worse`/`better` "
                 "and escapes are listed as not replayed.\n");
    int tf = 0, tm = 0;
    for (int w = 0; w < NWHICH; w++) {
        const which_t *wh = &WHICH[w];
        char (*mine)[1024] = calloc(nrows, sizeof(rows[0]));
        int nm = 0;
        const char *grade = "";
        for (int r = 0; r < nrows; r++) {
            char *tab = strchr(rows[r], '\t');
            if (!tab) continue;
            char fname[160];
            const char *f1 = tab + 1;
            const char *t2 = strchr(f1, '\t');
            if (!t2) continue;
            snprintf(fname, sizeof fname, "%.*s", (int) (t2 - f1), f1);
            if (!strcmp(fname, wh->file)) {
                memcpy(mine[nm++], rows[r], sizeof(rows[0]));
                grade = !strncmp(rows[r], "constructed", 11) ? "constructed"
                      : !strncmp(rows[r], "reconstructed", 13) ? "reconstructed" : "recorded";
            }
        }
        fprintf(out, "\n### %s (%s) - %s\n\n", wh->file, grade, wh->why);
        if (!wh->hyp[0]) {
            fprintf(out, "Not calibration evidence: the answers were written, not given. "
                         "%d answer(s) skipped.\n", nm);
            free(mine);
            continue;
        }
        /* In a child: world_reset and the fibers leave state behind. */
        int fd[2];
        if (pipe(fd)) return 2;
        fflush(out);
        pid_t pid = fork();
        if (pid == 0) {
            close(fd[0]);
            calib_out_t co;
            replay(wh, mine, nm, &co);
            if (write(fd[1], &co, sizeof co) != (ssize_t) sizeof co) _exit(3);
            _exit(0);
        }
        close(fd[1]);
        calib_out_t co;
        memset(&co, 0, sizeof co);
        ssize_t got = 0, k;
        while (got < (ssize_t) sizeof co
               && (k = read(fd[0], (char *) &co + got, sizeof co - (size_t) got)) > 0) {
            got += k;
        }
        close(fd[0]);
        int st;
        waitpid(pid, &st, 0);
        if (got != (ssize_t) sizeof co) {
            fprintf(out, "The replay crashed (status %d) - not counted.\n", st);
            free(mine);
            continue;
        }
        fprintf(out, "%d of %d replayed answers reproduced (%d not replayed).\n\n"
                     "| | question | person answered | model + operator answer | why it differs |\n"
                     "|---|---|---|---|---|\n%s", co.matched, co.frames, co.skipped,
                co.lines);
        tf += co.frames;
        tm += co.matched;
        free(mine);
    }
    fprintf(out, "\n**Total: %d of %d replayed answers reproduced.**\n", tm, tf);
    fclose(out);
    fprintf(stderr, "calib: %d of %d answers reproduced -> %s\n", tm, tf, argv[1]);
    return 0;
}
