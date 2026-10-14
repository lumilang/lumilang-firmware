/* One lamp step at the server's word (HW-86; the order is HW-76's): the probe decides nothing. */
/* @req HW-86 begin */
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_profiles.h"
#include "logic.h"
#include "probe.h"

#define LAMP_GROUP_MAX     8       /* rail.c's STEP_GROUP_MAX: the server's groups */
#define LAMP_HOLD_MIN_MS   1000
#define LAMP_HOLD_MAX_MS   60000
#define LAMP_HOLD_MS       20000
#define LAMP_SOFT_START_MS 50      /* a switched rail's soft start, as for a map's power enable */

static lamp_map_t s_map;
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
    probe_emitf("{\"t\":\"lamp_map\",\"id\":\"%s\",\"ctrl\":\"%s\",\"bus\":\"%s\",\"ready\":%s,\"pins\":[%s],"
                "\"ignored\":\"%s\"}", s_map.id, s_map.controller, pl_bus_name(s_map.bus),
                lamp_map_ready(&s_map) ? "true" : "false", pins, s_map.ignored);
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
    for (int index = 0; step->white && index < s_map.power_count; index++) {
        int gpio = s_map.power[index][0];
        const char *why = probe_step_pin_refused(gpio, NULL);
        if (why) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"lamp refused: the map's power enable GPIO %d is %s\",\"pin\":%d}",
                        gpio, why, gpio);
            return true;
        }
    }
    return false;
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

static const char *lamp_white(unsigned long long *failed)
{
    for (int index = 0; index < s_map.power_count; index++) {
        *failed |= probe_drive_checked(s_map.power[index][0], s_map.power[index][1]) ? 0 : 1ULL << s_map.power[index][0];
    }
    vTaskDelay(pdMS_TO_TICKS(LAMP_SOFT_START_MS));
    return probe_panel_up_map(&s_map) && probe_fill(0xFFFF) ? "true" : "\"failed\"";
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
    probe_panel_down();
    for (int index = 0; step.white && index < s_map.power_count; index++) {
        probe_release_one(s_map.power[index][0]);
    }
    probe_release(step.pins, step.count);
    lamp_record(&step, drove, failed, white, answer);
}
/* @req end */
