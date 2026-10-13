/*
 * The rail measurement (HW-79): drive one pin at the weakest strength, read
 * how every other pin idles under each internal pull, let go, read again, and
 * report the difference. Some boards power the panel and touch controller
 * through a switch a GPIO closes (T-Display-S3: GPIO15); closing it puts
 * pull-ups and powered inputs on other pins. Which pin is the enable is the
 * server's decision; this file measures and, when told to, holds.
 */
/* @req HW-79 begin */
#include <string.h>
#include <stdlib.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_profiles.h"
#include "logic.h"
#include "probe.h"

#define RAIL_SETTLE_MS   50    /* an LDO's soft start and its output capacitor */
#define RAIL_RELEASE_MS 200
#define RAIL_PULL_MS      3

static pl_idle_t s_base[49], s_again[49], s_now[49];
static unsigned long long s_driven;   /* never pulled while they are the pins under test */

static bool watched(int gpio)
{
    return gpio > 0 && !(s_driven >> gpio & 1ULL) && !probe_pin_is_dangerous(gpio)
           && !pl_pin_boot_strap(probe_chip_kind(), gpio);
}

static void pull_all(bool up)
{
    for (int gpio = 0; gpio < 49; gpio++) {
        if (watched(gpio)) {
            gpio_config_t config = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT,
                                 .pull_up_en = up ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
                                 .pull_down_en = up ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE};
            gpio_config(&config);
        }
    }
    vTaskDelay(pdMS_TO_TICKS(RAIL_PULL_MS));
}

/* Every watched pin under each pull at once - a pull cannot contend with anything. */
static void snapshot(pl_idle_t *out)
{
    pull_all(true);
    for (int gpio = 0; gpio < 49; gpio++) {
        out[gpio].up = watched(gpio) ? (signed char) gpio_get_level(gpio) : -1;
    }
    pull_all(false);
    for (int gpio = 0; gpio < 49; gpio++) {
        out[gpio].down = watched(gpio) ? (signed char) gpio_get_level(gpio) : -1;
        if (watched(gpio)) {
            probe_release_one(gpio);
        }
    }
}

static bool chip_named(const char *chip_names)
{
    static const char *const NAMES[] = {
        [PL_CHIP_ESP32] = "ESP32", [PL_CHIP_S2_S3] = "ESP32-S2", [PL_CHIP_S3] = "ESP32-S3", [PL_CHIP_P4] = "ESP32-P4",
    };
    pl_chip_t chip = probe_chip_kind();
    const char *mine = (size_t) chip < sizeof(NAMES) / sizeof(NAMES[0]) ? NAMES[chip] : NULL;
    for (const char *at = chip_names; mine && *at; at += strcspn(at, "/"), at += (*at == '/')) {
        size_t length = strcspn(at, "/");
        if ((length == strlen(mine) && !strncmp(at, mine, length)) || (length == 7 && !strncmp(at, "unknown", 7))) {
            return true;
        }
    }
    return false;
}

static int add(int *pins, int *levels, int count, int gpio, int level)
{
    for (int earlier = 0; earlier < count; earlier++) {
        if (pins[earlier] == gpio) {
            return count;
        }
    }
    pins[count] = gpio;
    levels[count] = level < 0 ? 1 : level;
    return count + 1;
}

/* The corpus's power enables for this chip, most boards first, then every pin a
 * lamp search may drive; never one both pulls already read high. */
static int candidates(int *pins, int *levels, int *from_corpus)
{
    int count = 0;
    for (int row = 0; row < PROBE_POWER_ENABLE_COUNT; row++) {
        const probe_power_enable_t *enable = &PROBE_POWER_ENABLES[row];
        if (watched(enable->pin) && chip_named(enable->mcus)) {
            count = add(pins, levels, count, enable->pin, enable->level);
        }
    }
    *from_corpus = count;
    for (int gpio = 1; gpio < 49; gpio++) {
        int millivolts = -1;
        probe_pin_reading_t raw;
        if (!watched(gpio) || (s_base[gpio].up == 1 && s_base[gpio].down == 1)) {
            continue;
        }
        pl_bl_tier_t tier = pl_backlight_tier(probe_pin_observe_ex(gpio, &millivolts, &raw), millivolts, raw.mv_up);
        if (tier == PL_BL_FREE || tier == PL_BL_PULLED || tier == PL_BL_UNKNOWN) {
            count = add(pins, levels, count, gpio, 1);
        }
    }
    return count;
}

/* One candidate: driven, read, let go, read again; the record names both. */
static void measure(int gpio, int level, const char *source)
{
    probe_emitf("{\"t\":\"driving\",\"pins\":[%d],\"level\":%d,\"how\":\"drive\",\"ma\":5,\"checked\":true,"
                "\"why\":\"rail test\"}", gpio, level);
    bool drove = probe_drive_checked(gpio, level);
    vTaskDelay(pdMS_TO_TICKS(RAIL_SETTLE_MS));
    s_driven = 1ULL << gpio;
    snapshot(s_now);
    s_driven = 0;
    unsigned long long changed = drove ? pl_idle_changed(s_base, s_again, s_now, gpio) : 0;
    probe_release_one(gpio);
    probe_emitf("{\"t\":\"released\"}");
    vTaskDelay(pdMS_TO_TICKS(RAIL_RELEASE_MS));
    snapshot(s_now);
    unsigned long long stayed = pl_idle_changed(s_base, s_again, s_now, gpio) & changed;
    char moved[160], back[160];
    pl_join_bits(moved, sizeof moved, changed);
    pl_join_bits(back, sizeof back, changed & ~stayed);
    probe_emitf("{\"t\":\"rail\",\"gpio\":%d,\"level\":%d,\"source\":\"%s\",\"drove\":%s,\"changed\":[%s],"
                "\"came_back\":[%s]}", gpio, level, source, drove ? "true" : "false", moved, back);
}

static void sweep(int only, int level)
{
    static int pins[49], levels[49];
    int from_corpus = 0, count = 1;
    snapshot(s_base);
    snapshot(s_again);
    pins[0] = only;
    levels[0] = level;
    if (only < 0) {
        count = candidates(pins, levels, &from_corpus);
    }
    char list[200];
    pl_join_ints(list, sizeof list, pins, count);
    probe_emitf("{\"t\":\"note\",\"msg\":\"rail measurement, the corpus's power enables first: %s. These are the "
                "only pins about to be driven.\"}", list);
    for (int pin_index = 0; pin_index < count; pin_index++) {
        measure(pins[pin_index], levels[pin_index],
                pin_index < from_corpus ? "corpus" : only >= 0 ? "asked" : "search");
    }
    probe_emitf("{\"t\":\"rail\",\"phase\":\"done\",\"pins\":%d,\"note\":\"measured, not decided: which pin is "
                "a supply enable is the server's call\"}", count);
}

static void hold(int gpio, int level)
{
    if (!probe_drive_checked(gpio, level)) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"GPIO %d cannot be held: reserved, struck off or contended\"}", gpio);
        return;
    }
    probe_rail_hold(gpio);
    probe_emitf("{\"t\":\"holding\",\"pins\":[%d],\"level\":%d,\"ma\":5,\"why\":\"power rail\",\"msg\":\"GPIO %d "
                "is held %s at the weakest drive until `rail release`; nothing measures, pulls or releases it "
                "before then\"}", gpio, level, gpio, level ? "high" : "low");
}

static void release(void)
{
    int was = probe_rail_held();
    if (was < 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no rail is held\"}");
        return;
    }
    probe_rail_hold(-1);
    probe_release_one(was);
    probe_emitf("{\"t\":\"released\",\"what\":\"power rail\",\"pins\":[%d]}", was);
}

/* A command this state allows: no panel up, not in safe mode, a GPIO that exists, and one to hold. */
static bool allowed(const char *pin_word, int gpio, bool holding)
{
    bool pin_ok = pin_word ? gpio > 0 && gpio <= 48 : !holding;
    if (pin_ok && !probe_safe_mode() && !probe_panel_is_up()) {
        return true;
    }
    probe_emitf("{\"t\":\"err\",\"msg\":\"usage: rail [GPIO [high|low]] | rail hold GPIO [high|low] | "
                "rail release - not while a panel is up or in safe mode\"}");
    return false;
}

/* Parses `[hold|release] [GPIO [high|low]]`. */
void probe_rail_command(char *words)
{
    char *save = NULL;
    char *word = strtok_r(words, " ", &save);
    if (word && !strcmp(word, "release")) {
        release();
        return;
    }
    bool holding = word && !strcmp(word, "hold");
    char *pin_word = holding ? strtok_r(NULL, " ", &save) : word;
    char *level_word = strtok_r(NULL, " ", &save);
    int gpio = pin_word ? atoi(pin_word) : -1;
    int level = !(level_word && !strcmp(level_word, "low"));
    if (!allowed(pin_word, gpio, holding)) {
        return;
    }
    if (holding) {
        hold(gpio, level);
    } else {
        sweep(pin_word ? gpio : -1, level);
    }
}
/* ---- step: a group driven, the board re-read and scanned, then let go - the server's experiment -------- */

#define STEP_GROUP_MAX 8      /* the most pins one step drives at once, as agreed with the server */
#define STEP_PAIRS_MAX 4
#define STEP_HOLD_MIN_MS 50

typedef struct {
    int pins[STEP_GROUP_MAX], levels[STEP_GROUP_MAX], count;
    int pairs[STEP_PAIRS_MAX][2], pair_count;
    int hold_ms, control;
} step_t;

/* Straps a step never drives: sampled at reset, so a reset while held changes how the chip boots. */
static bool step_strap(int gpio)
{
    static const signed char SAMPLED_AT_RESET[] = {0, 3, 45, 46};
    for (size_t index = 0; index < sizeof SAMPLED_AT_RESET && probe_chip_kind() == PL_CHIP_S3; index++) {
        if (SAMPLED_AT_RESET[index] == gpio) {
            return true;
        }
    }
    return gpio == 0 || pl_pin_boot_strap(probe_chip_kind(), gpio);
}

/* Why a pin may not join a step, or NULL. */
static const char *step_pin_refused(int gpio)
{
    if (gpio < 0 || gpio > 48 || probe_pin_is_dangerous(gpio)) {
        return "reserved, held or not a GPIO";
    }
    if (step_strap(gpio)) {
        return "a boot strap";
    }
    int millivolts = -1;
    probe_pin_reading_t raw;
    const char *state = probe_pin_observe_ex(gpio, &millivolts, &raw);
    return (!strcmp(state, "active") || !strcmp(state, "unstable")) ? "measured driven by another chip" : NULL;
}

static bool step_parse_pins(step_t *step, char *value)
{
    char *save = NULL;
    for (char *item = strtok_r(value, ",", &save); item; item = strtok_r(NULL, ",", &save)) {
        if (step->count == STEP_GROUP_MAX) {
            return false;
        }
        char *colon = strchr(item, ':');
        step->pins[step->count] = atoi(item);
        step->levels[step->count++] = colon ? atoi(colon + 1) != 0 : 1;
    }
    return step->count > 0;
}

static bool step_parse_pairs(step_t *step, char *value)
{
    char *save = NULL;
    for (char *item = strtok_r(value, ",", &save); item; item = strtok_r(NULL, ",", &save)) {
        char *slash = strchr(item, '/');
        if (!slash || step->pair_count == STEP_PAIRS_MAX) {
            return false;
        }
        step->pairs[step->pair_count][0] = atoi(item);
        step->pairs[step->pair_count++][1] = atoi(slash + 1);
    }
    return true;
}

/* `pins=G:L,... [hold=MS] [pairs=SDA/SCL,...] [control=G]`; false on anything else. */
static bool step_parse(step_t *step, char *words)
{
    char *save = NULL;
    bool ok = true;
    *step = (step_t) {.hold_ms = STEP_HOLD_MIN_MS, .control = -1};
    for (char *word = strtok_r(words, " ", &save); word && ok; word = strtok_r(NULL, " ", &save)) {
        char *value = strchr(word, '=');
        ok = value != NULL;
        if (ok) {
            *value++ = '\0';
            ok = !strcmp(word, "pins") ? step_parse_pins(step, value)
               : !strcmp(word, "pairs") ? step_parse_pairs(step, value)
               : !strcmp(word, "hold") ? (step->hold_ms = atoi(value)) >= STEP_HOLD_MIN_MS
               : !strcmp(word, "control") ? (step->control = atoi(value)) > 0 : false;
        }
    }
    return ok && step->count > 0;
}

/* The first reason the step is refused, said, or false when it may run. */
static bool step_refused(const step_t *step)
{
    unsigned long long pair_pins = 0;
    for (int pair = 0; pair < step->pair_count; pair++) {
        pair_pins |= 1ULL << step->pairs[pair][0] | 1ULL << step->pairs[pair][1];
    }
    for (int index = -1; index < step->count; index++) {
        int gpio = index < 0 ? step->control : step->pins[index];
        const char *why = gpio < 0 && index < 0 ? NULL : (pair_pins >> gpio & 1ULL) ? "one of the pairs to scan"
                                                                                       : step_pin_refused(gpio);
        if (why) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"step refused: GPIO %d is %s\",\"pin\":%d}", gpio, why, gpio);
            return true;
        }
    }
    return false;
}

/* Every pair scanned now; kept counts (-1: refused or implausible) as a JSON list body. */
static void step_scan(const step_t *step, char *out, size_t size)
{
    out[0] = '\0';
    for (int pair = 0; pair < step->pair_count; pair++) {
        size_t used = strlen(out);
        snprintf(out + used, size - used, "%s%d", pair ? "," : "",
                 probe_i2c_scan_pair(step->pairs[pair][0], step->pairs[pair][1]));
    }
}

/* One group held, read, scanned, let go and read again; `tag` names it in the record. */
static void step_run(const step_t *step, const int *pins, const int *levels, int count, const char *tag)
{
    char list[64], during[32], before[32], moved[160], back[160];
    snapshot(s_base);
    snapshot(s_again);
    step_scan(step, before, sizeof before);
    pl_join_ints(list, sizeof list, pins, count);
    probe_emitf("{\"t\":\"driving\",\"pins\":[%s],\"how\":\"drive\",\"ma\":5,\"checked\":true,\"why\":\"step %s\"}",
                list, tag);
    s_driven = 0;
    for (int index = 0; index < count; index++) {
        s_driven |= probe_drive_checked(pins[index], levels[index]) ? 1ULL << pins[index] : 0;
    }
    vTaskDelay(pdMS_TO_TICKS(step->hold_ms));
    snapshot(s_now);
    step_scan(step, during, sizeof during);
    unsigned long long driven = s_driven, changed = pl_idle_changed(s_base, s_again, s_now, -1) & ~driven;
    probe_release(pins, count);
    s_driven = 0;
    probe_emitf("{\"t\":\"released\"}");
    vTaskDelay(pdMS_TO_TICKS(RAIL_RELEASE_MS));
    snapshot(s_now);
    unsigned long long stayed = pl_idle_changed(s_base, s_again, s_now, -1) & changed;
    pl_join_bits(moved, sizeof moved, changed);
    pl_join_bits(back, sizeof back, changed & ~stayed);
    pl_join_bits(list, sizeof list, driven);
    probe_emitf("{\"t\":\"step\",\"group\":\"%s\",\"drove\":[%s],\"hold_ms\":%d,\"changed\":[%s],"
                "\"came_back\":[%s],\"returned\":%s,\"kept_before\":[%s],\"kept_during\":[%s]}",
                tag, list, step->hold_ms, moved, back, stayed ? "false" : "true", before, during);
}

/* `step pins=G:L,... [hold=MS] [pairs=SDA/SCL,...] [control=G]`: the server's experiment, executed safely. */
void probe_step_command(char *words)
{
    step_t step;
    if (!step_parse(&step, words) || probe_safe_mode() || probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: step pins=G:L,... (at most %d) [hold=MS, at least %d] "
                    "[pairs=SDA/SCL,...] [control=G] - not while a panel is up or in safe mode\"}",
                    STEP_GROUP_MAX, STEP_HOLD_MIN_MS);
        return;
    }
    if (step_refused(&step)) {
        return;
    }
    step_run(&step, step.pins, step.levels, step.count, "test");
    if (step.control > 0) {
        static const int HIGH = 1;
        step_run(&step, &step.control, &HIGH, 1, "control");
    }
}
/* @req end */
