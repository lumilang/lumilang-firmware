/* One lamp step at the server's word (HW-86; the order is HW-76's): the probe decides nothing. */
/* @req HW-86 @req HW-92 @req HW-108 @req HW-107 @req HW-111 @req HW-136 @req HW-112 begin */
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "panel_map.h"
#include "logic.h"
#include "probe.h"

#define LAMP_GROUP_MAX     8       /* rail.c's STEP_GROUP_MAX: the server's groups */
#define LAMP_HOLD_MIN_MS   1000
#define LAMP_HOLD_MAX_MS   60000
#define LAMP_HOLD_MS       20000
#define LAMP_SOFT_START_MS 50      /* a switched rail's soft start, as for a map's power enable */
#define LAMP_BLINK_MIN_MS  400     /* a period; the lamp is on for half of it */
#define LAMP_BLINK_MAX_MS  4000
#define LAMP_SHOW_MAX      8       /* "again" is a request, not an answer: eight on one step end it unanswered */
#define BLINK_TICK_MS      20      /* how finely the blink task notices it must stop */
#define BLINK_STOP_MS      2000
#define BLINK_STACK_BYTES  4096    /* a frame fill draws from this task */

static lamp_map_t s_map;
static bool lines_refused(void);
static bool s_map_cleared;
static pl_confirmed_t s_confirmed;   /* @req HW-8. This boot's: gone with a restart, as the panel in front of the person may be */

typedef struct {
    int pins[LAMP_GROUP_MAX], levels[LAMP_GROUP_MAX], count;
    int hold_ms, blink_ms;   /* blink_ms 0: steady */
    bool white;
} lamp_step_t;

/* A zeroed map names GPIO 0 in every slot, so it is cleared before its first use. */
static lamp_map_t *staged(void)
{
    if (!s_map_cleared) {
        lamp_map_clear(&s_map);
        s_map_cleared = true;
    }
    return &s_map;
}

static bool map_word_taken(void *target, const char *key, char *value)
{
    const char *why = lamp_map_word(target, key, value);
    if (why) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"lamp map refused %s: %s\",\"key\":\"%s\"}", key, why, key);
    }
    return why == NULL;
}

static void map_command(char *words)
{
    if (!strcmp(words, "clear")) {
        lamp_map_clear(staged());
    } else if (!probe_words_parse(words, map_word_taken, staged())) {
        return;
    }
    char pins[200];
    pl_join_bits(pins, sizeof pins, lamp_map_pins(&s_map));
    const char *missing = lamp_map_missing(&s_map);
    probe_emitf("{\"t\":\"lamp_map\",\"id\":\"%s\",\"ctrl\":\"%s\",\"bus\":\"%s\",\"ready\":%s,\"why\":%s%s%s,"
                "\"pins\":[%s],\"ignored\":\"%s\"}", s_map.id, s_map.controller, pl_bus_name(s_map.bus),
                missing ? "false" : "true", missing ? "\"" : "", missing ? missing : "null", missing ? "\"" : "", pins,
                s_map.ignored);
}

static bool lamp_word(void *target, const char *key, char *value)
{
    lamp_step_t *step = target;
    if (!strcmp(key, "pins")) {
        return probe_pin_levels_parse(value, step->pins, step->levels, &step->count, LAMP_GROUP_MAX);
    }
    if (!strcmp(key, "hold")) {
        step->hold_ms = atoi(value);
        return step->hold_ms >= LAMP_HOLD_MIN_MS && step->hold_ms <= LAMP_HOLD_MAX_MS;
    }
    if (!strcmp(key, "blink")) {
        step->blink_ms = atoi(value);
        return step->blink_ms >= LAMP_BLINK_MIN_MS && step->blink_ms <= LAMP_BLINK_MAX_MS;
    }
    if (!strcmp(key, "white")) {
        step->white = !strcmp(value, "1");
        return step->white || !strcmp(value, "0");
    }
    return false;
}

static bool lamp_refused(const lamp_step_t *step)
{
    unsigned long long map_pins = step->white ? lamp_map_pins(&s_map) : 0, seen = 0;
    for (int index = 0; index < step->count; index++) {
        int gpio = step->pins[index];
        const char *why = gpio >= 0 && gpio <= 48 && (seen >> gpio & 1) ? "named twice in the group"
                        : gpio >= 0 && gpio <= 48 && (map_pins >> gpio & 1) ? "a pin the map uses"
                        : probe_step_pin_refused(gpio, NULL);
        if (why) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"lamp refused: GPIO %d is %s\",\"pin\":%d}", gpio, why, gpio);
            return true;
        }
        seen |= 1ULL << gpio;
    }
    return step->white && lines_refused();
}

static bool lamp_parse(lamp_step_t *step, char *words)
{
    *step = (lamp_step_t) {.hold_ms = LAMP_HOLD_MS};
    bool parsed = probe_words_parse(words, lamp_word, step);
    if (parsed && step->white && !lamp_map_ready(staged())) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"lamp refused: white needs a map with ctrl, bus and sig - "
                    "send lamp map first\"}");
        return false;
    }
    if (parsed && step->blink_ms && !step->count && !step->white) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"lamp refused: blink needs pins or white - nothing would blink\"}");
        return false;
    }
    if (!parsed || probe_safe_mode() || probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: lamp [pins=G:L,... (at most %d)] [white=0|1] [hold=MS, %d-%d] "
                    "[blink=MS, %d-%d] | lamp map KEY=VALUE ... | lamp map clear - not while a panel is up or in safe mode\"}",
                    LAMP_GROUP_MAX, LAMP_HOLD_MIN_MS, LAMP_HOLD_MAX_MS, LAMP_BLINK_MIN_MS, LAMP_BLINK_MAX_MS);
        return false;
    }
    return !lamp_refused(step);
}

/* The map's power enables held through their soft start; `failed` gains an enable whose readback did not arrive. */
static void power_hold(pl_at_t at, unsigned long long *failed)
{
    for (int index = 0; index < s_map.power_count; index++) {
        int gpio = s_map.power[index][0];
        if (!probe_drive_checked(gpio, s_map.power[index][1])) {
            *failed |= 1ULL << gpio;
        } else if (at == PL_AT_FIRMWARE) {
            probe_pad_strength(gpio, false);
        }
    }
    vTaskDelay(pdMS_TO_TICKS(LAMP_SOFT_START_MS));
}

static void power_release(void)
{
    for (int index = 0; index < s_map.power_count; index++) {
        probe_release_one(s_map.power[index][0]);
    }
}

static bool map_up(pl_at_t at, unsigned long long *failed)
{
    power_hold(at, failed);
    return (at != PL_AT_FIRMWARE || !*failed) && probe_panel_up_map(&s_map, at, failed);
}

static void map_down(void)
{
    probe_panel_down();
    power_release();
}

/* A line of the map that `step` refuses (reserved, driven by another chip), said; -1 is no line. */
static bool line_refused(int gpio, const char *what)
{
    const char *why = gpio >= 0 ? probe_step_pin_refused(gpio, NULL) : NULL;
    if (why) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"refused: the map's %s GPIO %d is %s\",\"pin\":%d}", what, gpio, why, gpio);
    }
    return why != NULL;
}

/* A power enable or an expander I2C pin the map holds that `step` refuses, said; false when none. */
static bool lines_refused(void)
{
    for (int index = 0; index < s_map.power_count; index++) {
        if (line_refused(s_map.power[index][0], "power enable")) {
            return true;
        }
    }
    for (int line = 0; s_map.expander[0] && line < 3; line++) {   /* @req HW-201: an init line beside the expander's */
        if (line_refused(s_map.init_spi[line], "init bus")) {
            return true;
        }
    }
    return line_refused(s_map.expander_bus[0], "expander bus") || line_refused(s_map.expander_bus[1], "expander bus");
}

static const char *lamp_white(unsigned long long *failed)
{
    return map_up(PL_AT_GENTLE, failed) && probe_fill(0xFFFF) ? "true" : "\"failed\"";
}

/* The group blinks, or with no pins the frame goes white and black, on a task while the question is open. */
static struct {
    lamp_step_t step;   /* a copy: a task slow to stop must not read the caller's frame */
    volatile bool run;
    volatile unsigned long long failed;
    TaskHandle_t task;
} s_blink;

static void blink_edge(bool on)
{
    const lamp_step_t *step = &s_blink.step;
    for (int index = 0; index < step->count; index++) {
        if (!on) {
            probe_release_one(step->pins[index]);
        } else if (!probe_drive_checked(step->pins[index], step->levels[index])) {
            s_blink.failed |= 1ULL << step->pins[index];
        }
    }
    if (!step->count) {
        probe_fill(on ? 0xFFFF : 0x0000);
    }
}

static void blink_task(void *context)
{
    (void) context;
    bool on = true;   /* the caller has just driven and drawn the on state */
    while (s_blink.run) {
        for (int waited = 0; waited < s_blink.step.blink_ms / 2 && s_blink.run; waited += BLINK_TICK_MS) {
            vTaskDelay(pdMS_TO_TICKS(BLINK_TICK_MS));
        }
        if (s_blink.run) {
            on = !on;
            blink_edge(on);
        }
    }
    s_blink.task = NULL;
    vTaskDelete(NULL);
}

static bool blink_start(const lamp_step_t *step)
{
    if (s_blink.task) {
        return false;   /* the last blink never stopped: no second task over its pins */
    }
    s_blink.step = *step;
    s_blink.failed = 0;
    s_blink.run = true;
    if (xTaskCreate(blink_task, "probe_blink", BLINK_STACK_BYTES, NULL, 3, &s_blink.task) != pdPASS) {
        s_blink.task = NULL;
        s_blink.run = false;
    }
    return s_blink.run;
}

/* Waits until the task is gone, so the map comes down and the pins go free with nothing else moving them. */
static void blink_stop(unsigned long long *failed)
{
    s_blink.run = false;
    for (int waited = 0; waited < BLINK_STOP_MS && s_blink.task; waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    *failed |= s_blink.failed;
}

enum { LAMP_LIT, LAMP_DARK, LAMP_STEADY, LAMP_AGAIN };
static const probe_option_t LIT[] = {
    {"lit", "Lit or blinking: white, or a faint grey glow"},
    {"dark", "Dark"},
    {"steady", "Lit and steady: not blinking"},
    {"again", "Show me again"},
};

static int lamp_ask(const lamp_step_t *step, bool blinking)
{
    return probe_ask("lamp.lit", blinking
                     ? "Watch the SCREEN, not an LED, shaded or at an angle. It blinks about once a second. "
                       "Is it lit or blinking? A faint grey glow counts"
                     : "Look at the screen, shaded or at an angle. Is it lit? On an IPS panel a "
                       "faint grey glow counts as lit", PROBE_UI_BUTTONS, LIT, sizeof LIT / sizeof LIT[0], step->hold_ms);
}

static void pin_levels(char *out, size_t size, const int *pins, const int *levels, int count, int stride)
{
    out[0] = '\0';
    for (int index = 0; index < count; index++) {
        size_t used = strlen(out);
        snprintf(out + used, size - used, "%s%d:%d", index ? "," : "", pins[index * stride], levels[index * stride]);
    }
}

static void lamp_record(const lamp_step_t *step, unsigned long long drove, unsigned long long failed,
                        const char *white, int answer, int blink_ms, int shown, const char *straps)
{
    char asked[LAMP_GROUP_MAX * 6], power[LAMP_POWER_MAX * 6] = "", drove_list[64], failed_list[64], quoted[16] = "null";
    if (answer >= LAMP_LIT && answer <= LAMP_STEADY) {
        snprintf(quoted, sizeof quoted, "\"%s\"", LIT[answer].value);
    }
    pin_levels(asked, sizeof asked, step->pins, step->levels, step->count, 1);
    if (step->white) {
        pin_levels(power, sizeof power, &s_map.power[0][0], &s_map.power[0][1], s_map.power_count, 2);
    }
    pl_join_bits(drove_list, sizeof drove_list, drove);
    pl_join_bits(failed_list, sizeof failed_list, failed);
    probe_emitf("{\"t\":\"lamp\",\"asked\":\"%s\",\"drove\":[%s],\"failed\":[%s],\"map\":\"%s\",\"white\":%s,"
                "\"pwr\":\"%s\",\"answer\":%s,\"hold_ms\":%d,\"blink_ms\":%d,\"shown\":%d,\"ignored\":\"%s\"%s}",
                asked, drove_list, failed_list, step->white ? s_map.id : "", white, power,
                quoted, step->hold_ms, blink_ms, shown,
                step->white ? s_map.ignored : "", straps);
}

/* The strap pins among the group and, with white, the map's pins, named before anything is driven. */
static void straps_note(const lamp_step_t *step, char *list, size_t size)
{
    int pins[LAMP_GROUP_MAX + 49], count = 0;
    unsigned long long map_pins = step->white ? lamp_map_pins(&s_map) : 0;
    for (int index = 0; index < step->count; index++) {
        pins[count++] = step->pins[index];
    }
    for (int gpio = 0; gpio < 49; gpio++) {
        if (map_pins >> gpio & 1ULL) {
            pins[count++] = gpio;
        }
    }
    probe_straps_note(pins, count, list, size);
}

/* The group held at its levels, each read back: the pins that held, and `failed` gains those that did not. */
static unsigned long long group_drive(const lamp_step_t *step, unsigned long long *failed)
{
    unsigned long long drove = 0;
    for (int index = 0; index < step->count; index++) {
        bool held = probe_drive_checked(step->pins[index], step->levels[index]);
        drove |= held ? 1ULL << step->pins[index] : 0;
        *failed |= held ? 0 : 1ULL << step->pins[index];
    }
    return drove;
}

/* The question put until it is answered or timed out; `again` is a request, so it is put afresh, at most LAMP_SHOW_MAX times. */
static int lamp_ask_shown(const lamp_step_t *step, bool blinking, int *shown)
{
    int answer;
    do {
        answer = lamp_ask(step, blinking);
        (*shown)++;
    } while (answer == LAMP_AGAIN && *shown < LAMP_SHOW_MAX);
    return answer;
}

void probe_lamp_command(char *words)
{
    if (!strncmp(words, "map", 3) && (words[3] == ' ' || words[3] == '\0')) {
        map_command(words + 3 + (words[3] == ' '));
        return;
    }
    lamp_step_t step;
    if (!lamp_parse(&step, words)) {
        return;
    }
    if (step.white && (!probe_driver_check(&s_map) || probe_epaper_map(&s_map))) {   /* an e-paper has no lamp (HW-98) */
        lamp_record(&step, 0, 0, "\"none\"", -1, 0, 0, "");   /* nothing driven: not even the group */
        return;
    }
    if (step.white && s_map.bus == PL_BUS_RGB) {
        probe_rgb_consent();   /* asked before any pin moves; a no makes the frame "failed" */
    }
    char straps[48];
    unsigned long long failed = 0;
    straps_note(&step, straps, sizeof straps);
    unsigned long long drove = group_drive(&step, &failed);
    const char *white = step.white ? lamp_white(&failed) : "false";
    bool blinking = step.blink_ms && blink_start(&step);
    int shown = 0, answer = lamp_ask_shown(&step, blinking, &shown);
    if (blinking) {
        blink_stop(&failed);
    }
    if (step.white) {
        map_down();
    }
    probe_release(step.pins, step.count);
    lamp_record(&step, drove, failed, white, answer, blinking ? step.blink_ms : 0, shown, straps);
}
/* The staged map up for the touch marks, or the cause class it could not come up. */
const char *probe_staged_up(void)
{
    if (!lamp_map_ready(staged())) {
        return "map_unready";
    }
    if (probe_safe_mode() || probe_panel_is_up() || lines_refused()) {
        return "ctrl_refused";
    }
    if (!probe_driver_check(&s_map) || probe_epaper_map(&s_map)) {
        return "no_driver";
    }
    if (s_map.bus == PL_BUS_RGB) {
        probe_rgb_consent();
    }
    unsigned long long failed = 0;
    return map_up(pl_confirmed(&s_confirmed, &s_map) ? s_confirmed.at : PL_AT_GENTLE, &failed) ? NULL : "other";   /* the setting its colours were right at */
}

void probe_staged_down(void)
{
    map_down();
}

/* ---- draw: one picture through the staged map, and the person's answer about it -------------------------- */

typedef struct {
    const char *name, *id, *question;
    const probe_option_t *options;
    int count;
    uint16_t fill;   /* RGB565 of a full-screen fill, 0 for any other picture */
} draw_pattern_t;

static const probe_option_t BARS[] = {
    {"rgbw", "Red, green, blue, white"}, {"bgrw", "Blue, green, red, white"},
    {"inverted", "Cyan, magenta, yellow, black"}, {"inverted_bgr", "Yellow, magenta, cyan, black"},
    {"garbled", "Noise, stripes or wrong shapes"}, {"dark", "Nothing"}, {"unknown", "I do not know"},
};
/* What the person sees of a fill, as plain colours; the server works out the flags from the four fills. */
static const probe_option_t COLOURS[] = {
    {"black", "Black"}, {"white", "White"}, {"grey", "Grey"}, {"red", "Red"}, {"green", "Green"}, {"blue", "Blue"},
    {"cyan", "Cyan, light blue"}, {"magenta", "Magenta, pink or purple"}, {"yellow", "Yellow"}, {"other", "Another colour"},
    {"unknown", "I do not know"},
};
static const probe_option_t STRIPES[] = {
    {"ok", "Each ramp from black to its colour"}, {"garbled", "Something looks wrong"}, {"dark", "Nothing"},
    {"again", "Draw it again"}, {"unknown", "I do not know"},
};
static const probe_option_t CORNER[] = {
    {"tl", "Top left"}, {"tr", "Top right"}, {"bl", "Bottom left"}, {"br", "Bottom right"}, {"none", "No square"}, {"unknown", "I do not know"},
};
static const probe_option_t CORNERS[] = {
    {"both", "Both squares sit exactly in their corners"}, {"right", "Too far right: a gap at the left edge"},
    {"left", "Too far left: cut off at the left edge"}, {"down", "Too far down: a gap at the top edge"},
    {"up", "Too far up: cut off at the top edge"}, {"cut", "A square is missing entirely"}, {"skip", "Cannot tell"},
    {"garbled", "The picture is broken up"},   /* offered at the panel's settings only, as LETTER's */
};
/* The seven turns of the F the picture can show, by the page's names (tools/fpflow.js ORIENT_SHAPES); "ok" is the F as drawn. */
static const probe_option_t LETTER[] = {
    {"ok", "Like the F"}, {"mirror_x", "Mirrored left-right"}, {"upside_down", "Upside down"}, {"mirror_y", "Mirrored top-bottom"},
    {"turn_cw", "Quarter turn right"}, {"turn_ccw", "Quarter turn left"}, {"transpose", "Transposed"},
    {"transpose_anti", "Transposed, other way"}, {"none", "No letter"}, {"unknown", "I do not know"},
    {"garbled", "The picture is broken up"},
};
static const probe_option_t MILLIMETRES[] = {
    {"1", "About 1 mm"}, {"2", "About 2 mm"}, {"3", "About 3 mm"}, {"5", "About 5 mm"}, {"8", "8 mm or more"}, {"unknown", "I do not know"},
};

static const draw_pattern_t PATTERNS[] = {
    {"bars", "draw.bars", "Four bars were drawn, left to right. What colours do you see?", BARS, 7, 0},
    {"stripes", "draw.stripes", "Three ramps, R, G and B, each from black under the 0 to full red, green and blue. What do you see?", STRIPES, 5, 0},
    {"blue", "draw.blue", "The whole panel is filled with pure BLUE. Which colour do you see?", COLOURS, 11, 0x001F},
    {"red", "draw.red", "The whole panel is filled with pure RED. Which colour do you see?", COLOURS, 11, 0xF800},
    {"green", "draw.green", "The whole panel is filled with pure GREEN. Which colour do you see?", COLOURS, 11, 0x07E0},
    {"white", "draw.white", "The whole panel is filled with WHITE. Which colour do you see?", COLOURS, 11, 0xFFFF},
    {"corner", "draw.corner", "A white square was drawn in the top-left corner of the picture. Where is it on the glass?", CORNER, 6, 0},
    {"corners", "draw.corners", "Two white squares were drawn in opposite corners. Where do they sit on the glass?", CORNERS, 7, 0},
    {"letter", "draw.letter", "A white F was drawn. Which looks like it on the glass?", LETTER, 10, 0},
};

/* @req HW-8. How many of the pattern's answers this picture offers: the letter and the corners also carry the look at the panel's own
 * drive and clock, where "broken up" is the answer that matters. */
static int option_count(const draw_pattern_t *pattern, pl_at_t at)
{
    return pattern->count + (at == PL_AT_FIRMWARE && (pattern->options == LETTER || pattern->options == CORNERS));
}

static bool draw_picture(const draw_pattern_t *pattern, pl_at_t at)
{
    const char *name = pattern->name;
    if (pattern->fill) {
        return probe_fill(pattern->fill);
    }
    if (!strcmp(name, "bars")) {
        return probe_bars();
    }
    if (!strcmp(name, "stripes")) {
        return probe_ramps();
    }
    if (!strcmp(name, "letter")) {
        return probe_letter() && (at != PL_AT_FIRMWARE || probe_letter_band());
    }
    bool drawn = probe_fill(0x0000) && probe_mark_corner(0, 0xFFFF);
    return !strcmp(name, "corners") ? drawn && probe_mark_corner(3, 0xFFFF) : drawn;
}

/* The facts one answer settles, named for the service (HW-111); a name the answer leaves open is absent. */
static const struct {
    const char *pattern, *answer, *members;
} OBSERVED[] = {
    {"bars", "rgbw", "\"colour.order\":\"rgb\",\"colour.inverted\":false"},
    {"bars", "bgrw", "\"colour.order\":\"bgr\",\"colour.inverted\":false"},
    {"bars", "inverted", "\"colour.order\":\"rgb\",\"colour.inverted\":true"},
    {"bars", "inverted_bgr", "\"colour.order\":\"bgr\",\"colour.inverted\":true"},
    {"bars", "garbled", "\"image.garbled\":true"},
    {"bars", "unknown", "\"colour.order\":\"unknown\",\"colour.inverted\":\"unknown\""},
    {"stripes", "ok", "\"image.garbled\":false"},
    {"stripes", "garbled", "\"image.garbled\":true"},
    {"letter", "garbled", "\"image.garbled\":true"},
    {"corners", "garbled", "\"image.garbled\":true"},
};

static void draw_observed(char *out, size_t size, const char *pattern, const char *answer)
{
    out[0] = '\0';
    if (!strcmp(pattern, "letter") && strcmp(answer, "none") && strcmp(answer, "unknown") && strcmp(answer, "garbled") && answer[0]) {
        snprintf(out, size, "\"image.shape\":\"%s\"", answer);   /* "ok" is the F upright */
        return;
    }
    for (size_t row = 0; row < sizeof OBSERVED / sizeof OBSERVED[0]; row++) {
        if (!strcmp(pattern, OBSERVED[row].pattern) && !strcmp(answer, OBSERVED[row].answer)) {
            snprintf(out, size, "%s", OBSERVED[row].members);
        }
    }
}

static void draw_record(const draw_pattern_t *pattern, const char *drawn, const char *answer, int millimetres,
                        unsigned long long failed, int hold_ms, int shown, pl_at_t at)
{
    char failed_list[64], quoted[16] = "null", observed[96];
    pl_join_bits(failed_list, sizeof failed_list, failed);
    if (answer) {
        snprintf(quoted, sizeof quoted, "\"%s\"", answer);
    }
    draw_observed(observed, sizeof observed, pattern->name, answer ? answer : "");
    /* The drawn word and the flags it went out under, so a colour that matches no row can be told from a swap the bus never applied. */
    bool swapped = s_map.swap_bytes && (s_map.bus == PL_BUS_SPI || s_map.bus == PL_BUS_I80);
    char refreshes[24] = "";   /* @req HW-98: an e-paper's record says how many of the session's refreshes are spent */
    if (probe_epaper_map(&s_map)) {
        snprintf(refreshes, sizeof refreshes, ",\"refreshes\":%d", probe_epd_refreshes());
    }
    probe_emitf("{\"t\":\"draw\",\"pattern\":\"%s\",\"map\":\"%s\",\"drawn\":%s,\"answer\":%s,\"mm\":%d,\"failed\":[%s],"
                "\"hold_ms\":%d,\"shown\":%d,\"obs\":{%s},\"rgb565\":%u,\"bus\":\"%s\",\"bgr\":%d,\"invert\":%d,\"swap_bytes\":%d,\"swap_applied\":%d%s,\"at\":\"%s\",\"pclk_hz\":%d}",
                pattern->name, s_map.id, drawn, quoted, millimetres, failed_list, hold_ms, shown, observed, pattern->fill,
                pl_bus_name(s_map.bus), s_map.bgr, s_map.invert, s_map.swap_bytes, swapped, refreshes, pl_at_name(at), shown ? probe_panel_clock_hz() : 0);
}

/* The `hold=` and `at=` words left in `save`: false when one names no setting. */
static bool draw_words(char *save, int *hold_ms, pl_at_t *at)
{
    bool known = true;
    for (char *word = strtok_r(NULL, " ", &save); word; word = strtok_r(NULL, " ", &save)) {
        if (!strncmp(word, "hold=", 5)) {
            *hold_ms = atoi(word + 5);
        } else if (!strncmp(word, "at=", 3)) {
            known = known && pl_at_parse(word + 3, at);
        }
    }
    return known;
}

/* The pattern `words` names, its hold and what it is driven at, or NULL having said why. */
static const draw_pattern_t *draw_parse(char *words, int *hold_ms, pl_at_t *at)
{
    char *save = NULL, *name = strtok_r(words, " ", &save);
    const draw_pattern_t *pattern = NULL;
    *hold_ms = LAMP_HOLD_MS;
    *at = PL_AT_GENTLE;
    bool known = draw_words(save, hold_ms, at);
    for (size_t index = 0; name && index < sizeof PATTERNS / sizeof PATTERNS[0]; index++) {
        pattern = !strcmp(name, PATTERNS[index].name) ? &PATTERNS[index] : pattern;
    }
    if (pattern && known && *hold_ms >= LAMP_HOLD_MIN_MS && *hold_ms <= LAMP_HOLD_MAX_MS && lamp_map_ready(staged())
        && !probe_safe_mode() && !probe_panel_is_up() && !lines_refused()) {
        return pattern;
    }
    probe_emitf("{\"t\":\"err\",\"msg\":\"usage: draw bars|stripes|blue|red|green|white|corner|corners|letter [hold=MS, %d-%d] [at=gentle|slow|firmware] - after lamp map, "
                "not while a panel is up or in safe mode\"}", LAMP_HOLD_MIN_MS, LAMP_HOLD_MAX_MS);
    return NULL;
}

/* @req HW-98. An e-paper's picture: up, one refresh, down, all before the question, so no pin is driven while it is open. */
static const char *epd_picture(const draw_pattern_t *pattern, pl_at_t at, unsigned long long *failed)
{
    static const char *const WORDS[] = {"true", "\"failed\"", "\"none\""};   /* by probe_epd_t */
    if (!probe_epd_may_draw(s_map.id, pattern->name)) {
        return WORDS[PROBE_EPD_NONE];
    }
    const char *drawn = map_up(at, failed) ? WORDS[probe_epd_draw(pattern->name)] : WORDS[PROBE_EPD_STUCK];
    map_down();
    return drawn;
}

/* The picture drawn and asked until it is answered; `again` is a request, so it is drawn afresh, at most LAMP_SHOW_MAX times. */
static int draw_asked(const draw_pattern_t *pattern, int hold_ms, pl_at_t at, int *shown, const char **drawn, unsigned long long *failed)
{
    bool epaper = probe_epaper_map(&s_map);
    int answer;
    do {
        *drawn = epaper ? epd_picture(pattern, at, failed) : draw_picture(pattern, at) ? "true" : "\"failed\"";
        if (probe_panel_round() && (pattern->options == CORNER || pattern->options == CORNERS)) {
            probe_ask_box(touch_mark_inset(probe_panel_width(), probe_panel_height(), true));
        }
        answer = !strcmp(*drawn, "true") ? probe_ask(pattern->id, pattern->question, PROBE_UI_BUTTONS, pattern->options, option_count(pattern, at), hold_ms) : -1;
        (*shown)++;
    } while (answer >= 0 && !strcmp(pattern->options[answer].value, "again") && *shown < LAMP_SHOW_MAX);
    return answer >= 0 && !strcmp(pattern->options[answer].value, "again") ? -1 : answer;
}

/* The corners' follow-up card: how far off the squares sit. */
static int draw_millimetres(const draw_pattern_t *pattern, int answer, int hold_ms)
{
    if (pattern->options != CORNERS || answer < 1 || answer > 4) {
        return -1;
    }
    int pick = probe_ask("draw.mm", "About how far off is it?", PROBE_UI_BUTTONS, MILLIMETRES, sizeof MILLIMETRES / sizeof MILLIMETRES[0], hold_ms);
    return pick >= 0 && pick < 5 ? atoi(MILLIMETRES[pick].value) : -1;
}

/* @req HW-8. Whether a picture may go out at the panel's own drive and clock: false, said, before the person confirmed the screen on this
 * wiring, and on an RGB map whose timing is a guess the panel would not run. */
static bool firmware_allowed(void)
{
#if PROBE_QEMU
    return true;   /* no one looks at an emulator, and qemu_drive.py reads the pads at both settings */
#endif
    const char *why = probe_epaper_map(&s_map) ? "an e-paper is shown gently only: its three refreshes a session cannot carry the confirmation"
                    : !pl_confirmed(&s_confirmed, &s_map) ? "the ramps and the four colours have not all been answered as drawn on this wiring since boot"
                    : s_map.bus == PL_BUS_RGB && !s_map.rgb_set ? "the map states no rgb= timing, so what the panel runs is not known" : NULL;
    if (why) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"at\":\"firmware\",\"msg\":\"%s\"}", s_map.id, why);
    }
    return !why;
}

/* `draw bars|stripes|blue|red|green|white|corner|corners|letter [hold=MS] [at=gentle|slow|firmware]`: the staged map up with its power
 * enables, one picture, one question. */
void probe_draw_command(char *words)
{
    int hold_ms;
    pl_at_t at;
    const draw_pattern_t *pattern = draw_parse(words, &hold_ms, &at);
    if (!pattern) {
        return;
    }
    if (!probe_driver_check(&s_map) || (at == PL_AT_FIRMWARE && !firmware_allowed())) {
        draw_record(pattern, "\"none\"", NULL, -1, 0, hold_ms, 0, at);
        return;
    }
    if (s_map.bus == PL_BUS_RGB) {
        probe_rgb_consent();
    }
    unsigned long long failed = 0;
    int shown = 0, answer = -1;
    const char *drawn = "\"failed\"";
    if (probe_epaper_map(&s_map) || map_up(at, &failed)) {
        answer = draw_asked(pattern, hold_ms, at, &shown, &drawn, &failed);
    }
    int millimetres = draw_millimetres(pattern, answer, hold_ms);
    map_down();
    const char *said = answer >= 0 ? pattern->options[answer].value : NULL;
    pl_confirm_note(&s_confirmed, &s_map, at, pattern->name, said);
    draw_record(pattern, drawn, said, millimetres, failed, hold_ms, shown, at);
}

/* `display_id`: the staged map's power enables held while its controller id is read (HW-112). */
void probe_display_id_command(char *words)
{
    if ((words && words[0]) || !lamp_map_ready(staged()) || probe_safe_mode() || probe_panel_is_up() || lines_refused()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: display_id - after lamp map, not while a panel is up or in safe mode\"}");
        return;
    }
    unsigned long long failed = 0;
    power_hold(PL_AT_GENTLE, &failed);
    probe_display_id(&s_map);
    power_release();
}
/* @req end */
