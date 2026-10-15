/* One lamp step at the server's word (HW-86; the order is HW-76's): the probe decides nothing. */
/* @req HW-86 @req HW-92 begin */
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

static lamp_map_t s_map;
static bool power_refused(void);
static bool s_map_cleared;

typedef struct {
    int pins[LAMP_GROUP_MAX], levels[LAMP_GROUP_MAX], count;
    int hold_ms;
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
    return step->white && power_refused();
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
    if (!parsed || probe_safe_mode() || probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: lamp [pins=G:L,... (at most %d)] [white=0|1] [hold=MS, %d-%d] "
                    "| lamp map KEY=VALUE ... | lamp map clear - not while a panel is up or in safe mode\"}",
                    LAMP_GROUP_MAX, LAMP_HOLD_MIN_MS, LAMP_HOLD_MAX_MS);
        return false;
    }
    return !lamp_refused(step);
}

/* The map's power enables held, then the map up; `failed` gains an enable whose readback did not arrive. */
static bool map_up(unsigned long long *failed)
{
    for (int index = 0; index < s_map.power_count; index++) {
        *failed |= probe_drive_checked(s_map.power[index][0], s_map.power[index][1]) ? 0 : 1ULL << s_map.power[index][0];
    }
    vTaskDelay(pdMS_TO_TICKS(LAMP_SOFT_START_MS));
    return probe_panel_up_map(&s_map);
}

static void map_down(void)
{
    probe_panel_down();
    for (int index = 0; index < s_map.power_count; index++) {
        probe_release_one(s_map.power[index][0]);
    }
}

/* A power enable `step` refuses (reserved, a strap, driven by another chip), said; false when none. */
static bool power_refused(void)
{
    for (int index = 0; index < s_map.power_count; index++) {
        int gpio = s_map.power[index][0];
        const char *why = probe_step_pin_refused(gpio, NULL);
        if (why) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"refused: the map's power enable GPIO %d is %s\",\"pin\":%d}", gpio, why, gpio);
            return true;
        }
    }
    return false;
}

static const char *lamp_white(unsigned long long *failed)
{
    return map_up(failed) && probe_fill(0xFFFF) ? "true" : "\"failed\"";
}

static int lamp_ask(int hold_ms)
{
    static const probe_option_t LIT[] = {
        {"lit", "Lit: white, or a faint grey glow"},
        {"dark", "Dark"},
    };
    return probe_ask("lamp.lit", "Look at the screen, shaded or at an angle. Is it lit? On an IPS panel a "
                     "faint grey glow counts as lit", PROBE_UI_BUTTONS, LIT, 2, hold_ms);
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
                        const char *white, int answer)
{
    char asked[LAMP_GROUP_MAX * 6], power[LAMP_POWER_MAX * 6] = "", drove_list[64], failed_list[64];
    pin_levels(asked, sizeof asked, step->pins, step->levels, step->count, 1);
    if (step->white) {
        pin_levels(power, sizeof power, &s_map.power[0][0], &s_map.power[0][1], s_map.power_count, 2);
    }
    pl_join_bits(drove_list, sizeof drove_list, drove);
    pl_join_bits(failed_list, sizeof failed_list, failed);
    probe_emitf("{\"t\":\"lamp\",\"asked\":\"%s\",\"drove\":[%s],\"failed\":[%s],\"map\":\"%s\",\"white\":%s,"
                "\"pwr\":\"%s\",\"answer\":%s,\"hold_ms\":%d,\"ignored\":\"%s\"}", asked, drove_list, failed_list,
                step->white ? s_map.id : "", white, power,
                answer == 0 ? "\"lit\"" : answer == 1 ? "\"dark\"" : "null", step->hold_ms,
                step->white ? s_map.ignored : "");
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
    if (step.white && !probe_driver_check(&s_map)) {
        lamp_record(&step, 0, 0, "\"none\"", -1);   /* nothing driven: not even the group */
        return;
    }
    if (step.white && s_map.bus == PL_BUS_RGB) {
        probe_rgb_consent();   /* asked before any pin moves; a no makes the frame "failed" */
    }
    unsigned long long drove = 0, failed = 0;
    for (int index = 0; index < step.count; index++) {
        bool held = probe_drive_checked(step.pins[index], step.levels[index]);
        drove |= held ? 1ULL << step.pins[index] : 0;
        failed |= held ? 0 : 1ULL << step.pins[index];
    }
    const char *white = step.white ? lamp_white(&failed) : "false";
    int answer = lamp_ask(step.hold_ms);
    if (step.white) {
        map_down();
    }
    probe_release(step.pins, step.count);
    lamp_record(&step, drove, failed, white, answer);
}
/* ---- draw: one picture through the staged map, and the person's answer about it -------------------------- */

typedef struct {
    const char *name, *id, *question;
    const probe_option_t *options;
    int count;
} draw_pattern_t;

static const probe_option_t BARS[] = {
    {"rgbw", "Red, green, blue, white"}, {"bgrw", "Blue, green, red, white"},
    {"inverted", "Cyan, magenta, yellow, black"}, {"inverted_bgr", "Yellow, magenta, cyan, black"},
    {"garbled", "Noise, stripes or wrong shapes"}, {"dark", "Nothing"},
};
static const probe_option_t STRIPES[] = {
    {"ok", "Each colour group dims smoothly from left to right"}, {"order", "A bright stripe sits among dim ones"},
    {"tinted", "Every stripe is tinted one colour"}, {"halves", "The colour groups come in the wrong order"},
    {"garbled", "Noise, or no stripes at all"}, {"dark", "Nothing"},
};
static const probe_option_t CORNER[] = {
    {"tl", "Top left"}, {"tr", "Top right"}, {"bl", "Bottom left"}, {"br", "Bottom right"}, {"none", "No square"},
};
static const probe_option_t CORNERS[] = {
    {"both", "Both squares sit exactly in their corners"}, {"right", "Too far right: a gap at the left edge"},
    {"left", "Too far left: cut off at the left edge"}, {"down", "Too far down: a gap at the top edge"},
    {"up", "Too far up: cut off at the top edge"}, {"cut", "A square is missing entirely"}, {"skip", "Cannot tell"},
};
static const probe_option_t MILLIMETRES[] = {
    {"1", "About 1 mm"}, {"2", "About 2 mm"}, {"3", "About 3 mm"}, {"5", "About 5 mm"}, {"8", "8 mm or more"},
};

static const draw_pattern_t PATTERNS[] = {
    {"bars", "draw.bars", "Four bars were drawn, left to right. What colours do you see?", BARS, 6},
    {"stripes", "draw.stripes", "Sixteen stripes were drawn, three colour groups each dimming from left to right. What do you see?", STRIPES, 6},
    {"corner", "draw.corner", "A white square was drawn in the top-left corner of the picture. Where is it on the glass?", CORNER, 5},
    {"corners", "draw.corners", "Two white squares were drawn in opposite corners. Where do they sit on the glass?", CORNERS, 7},
};

static bool draw_picture(const char *name)
{
    if (!strcmp(name, "bars")) {
        return probe_bars();
    }
    if (!strcmp(name, "stripes")) {
        return probe_bit_stripes();
    }
    bool drawn = probe_fill(0x0000) && probe_mark_corner(0, 0xFFFF);
    return !strcmp(name, "corners") ? drawn && probe_mark_corner(3, 0xFFFF) : drawn;
}

static void draw_record(const draw_pattern_t *pattern, const char *drawn, const char *answer, int millimetres,
                        unsigned long long failed, int hold_ms)
{
    char failed_list[64], quoted[16] = "null";
    pl_join_bits(failed_list, sizeof failed_list, failed);
    if (answer) {
        snprintf(quoted, sizeof quoted, "\"%s\"", answer);
    }
    probe_emitf("{\"t\":\"draw\",\"pattern\":\"%s\",\"map\":\"%s\",\"drawn\":%s,\"answer\":%s,\"mm\":%d,\"failed\":[%s],"
                "\"hold_ms\":%d}", pattern->name, s_map.id, drawn, quoted, millimetres, failed_list, hold_ms);
}

/* The pattern `words` names and its hold, or NULL having said why. */
static const draw_pattern_t *draw_parse(char *words, int *hold_ms)
{
    char *save = NULL, *name = strtok_r(words, " ", &save), *hold_word = strtok_r(NULL, " ", &save);
    const draw_pattern_t *pattern = NULL;
    *hold_ms = hold_word && !strncmp(hold_word, "hold=", 5) ? atoi(hold_word + 5) : LAMP_HOLD_MS;
    for (size_t index = 0; name && index < sizeof PATTERNS / sizeof PATTERNS[0]; index++) {
        pattern = !strcmp(name, PATTERNS[index].name) ? &PATTERNS[index] : pattern;
    }
    if (pattern && *hold_ms >= LAMP_HOLD_MIN_MS && *hold_ms <= LAMP_HOLD_MAX_MS && lamp_map_ready(staged())
        && !probe_safe_mode() && !probe_panel_is_up() && !power_refused()) {
        return pattern;
    }
    probe_emitf("{\"t\":\"err\",\"msg\":\"usage: draw bars|stripes|corner|corners [hold=MS, %d-%d] - after lamp map, "
                "not while a panel is up or in safe mode\"}", LAMP_HOLD_MIN_MS, LAMP_HOLD_MAX_MS);
    return NULL;
}

/* `draw bars|stripes|corner|corners [hold=MS]`: the staged map up with its power enables, one picture, one question. */
void probe_draw_command(char *words)
{
    int hold_ms;
    const draw_pattern_t *pattern = draw_parse(words, &hold_ms);
    if (!pattern) {
        return;
    }
    if (!probe_driver_check(&s_map)) {
        draw_record(pattern, "\"none\"", NULL, -1, 0, hold_ms);
        return;
    }
    if (s_map.bus == PL_BUS_RGB) {
        probe_rgb_consent();
    }
    unsigned long long failed = 0;
    bool drawn = map_up(&failed) && draw_picture(pattern->name);
    int answer = drawn ? probe_ask(pattern->id, pattern->question, PROBE_UI_BUTTONS, pattern->options, pattern->count, hold_ms) : -1;
    int millimetres = -1;
    if (pattern->options == CORNERS && answer >= 1 && answer <= 4) {
        int pick = probe_ask("draw.mm", "About how far off is it?", PROBE_UI_BUTTONS, MILLIMETRES, 5, hold_ms);
        millimetres = pick >= 0 ? atoi(MILLIMETRES[pick].value) : -1;
    }
    map_down();
    draw_record(pattern, drawn ? "true" : "\"failed\"", answer >= 0 ? pattern->options[answer].value : NULL, millimetres, failed, hold_ms);
}
/* @req end */
