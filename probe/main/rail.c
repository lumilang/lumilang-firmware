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
    probe_rail_hold(gpio, level);
    probe_emitf("{\"t\":\"holding\",\"pins\":[%d],\"level\":%d,\"ma\":5,\"why\":\"power rail\",\"msg\":\"GPIO %d "
                "is held %s at the weakest drive until `rail release`; nothing measures, pulls or releases it "
                "before then\"}", gpio, level, gpio, level ? "high" : "low");
}

static void release(void)
{
    int was = probe_rail_held(NULL);
    if (was < 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no rail is held\"}");
        return;
    }
    probe_rail_hold(-1, 1);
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
#define STEP_HOLD_MIN_MS 50

typedef struct {
    int pins[STEP_GROUP_MAX], levels[STEP_GROUP_MAX], count;
    probe_pairs_t pairs;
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

const char *probe_step_pin_refused(int gpio, const probe_pairs_t *pairs)
{
    for (int pair = 0; pairs && pair < pairs->count; pair++) {
        if (pairs->pins[pair][0] == gpio || pairs->pins[pair][1] == gpio) {
            return "one of the pairs to scan";
        }
    }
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

bool probe_pin_levels_parse(char *value, int *pins, int *levels, int *count, int most)
{
    char *save = NULL;
    for (char *item = strtok_r(value, ",", &save); item; item = strtok_r(NULL, ",", &save)) {
        if (*count == most) {
            return false;
        }
        char *colon = strchr(item, ':');
        pins[*count] = atoi(item);
        levels[(*count)++] = colon ? atoi(colon + 1) != 0 : 1;
    }
    return *count > 0;
}

bool probe_pairs_parse(probe_pairs_t *pairs, char *value)
{
    char *save = NULL;
    for (char *item = strtok_r(value, ",", &save); item; item = strtok_r(NULL, ",", &save)) {
        char *slash = strchr(item, '/');
        if (!slash || pairs->count == PROBE_PAIRS_MAX) {
            return false;
        }
        pairs->pins[pairs->count][0] = atoi(item);
        pairs->pins[pairs->count++][1] = atoi(slash + 1);
    }
    return true;
}

bool probe_words_parse(char *words, probe_word_t take, void *target)
{
    char *save = NULL;
    bool ok = true;
    for (char *word = strtok_r(words, " ", &save); word && ok; word = strtok_r(NULL, " ", &save)) {
        char *value = strchr(word, '=');
        ok = value != NULL;
        if (ok) {
            *value++ = '\0';
            ok = take(target, word, value);
        }
    }
    return ok;
}

static bool step_word(void *target, const char *key, char *value)
{
    step_t *step = target;
    return !strcmp(key, "pins") ? probe_pin_levels_parse(value, step->pins, step->levels, &step->count, STEP_GROUP_MAX)
         : !strcmp(key, "pairs") ? probe_pairs_parse(&step->pairs, value)
         : !strcmp(key, "hold") ? (step->hold_ms = atoi(value)) >= STEP_HOLD_MIN_MS
         : !strcmp(key, "control") ? (step->control = atoi(value)) > 0 : false;
}

/* `pins=G:L,... [hold=MS] [pairs=SDA/SCL,...] [control=G]`; false on anything else. */
static bool step_parse(step_t *step, char *words)
{
    *step = (step_t) {.hold_ms = STEP_HOLD_MIN_MS, .control = -1};
    return probe_words_parse(words, step_word, step) && step->count > 0;
}

/* The first reason the step is refused, said, or false when it may run. */
static bool step_refused(const step_t *step)
{
    for (int index = -1; index < step->count; index++) {
        int gpio = index < 0 ? step->control : step->pins[index];
        const char *why = gpio < 0 && index < 0 ? NULL : probe_step_pin_refused(gpio, &step->pairs);
        if (why) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"step refused: GPIO %d is %s\",\"pin\":%d}", gpio, why, gpio);
            return true;
        }
    }
    return false;
}

void probe_pairs_json(const probe_pairs_t *pairs, char *out, size_t size)
{
    out[0] = '\0';
    for (int pair = 0; pair < pairs->count; pair++) {
        size_t used = strlen(out);
        snprintf(out + used, size - used, "%s[%d,%d]", pair ? "," : "", pairs->pins[pair][0], pairs->pins[pair][1]);
    }
}

/* Every pair scanned now; kept counts (-1: refused or implausible) as a JSON list body. */
static void pairs_scan(const probe_pairs_t *pairs, char *out, size_t size)
{
    int kept[PROBE_PAIRS_MAX];
    for (int pair = 0; pair < pairs->count; pair++) {
        kept[pair] = probe_i2c_scan_pair(pairs->pins[pair][0], pairs->pins[pair][1]);
    }
    pl_join_ints(out, size, kept, pairs->count);
}

void probe_effect_measure(const probe_pairs_t *pairs, int hold_ms, probe_change_t change, void *context,
                          probe_effect_t *out)
{
    snapshot(s_base);
    snapshot(s_again);
    pairs_scan(pairs, out->kept_before, sizeof out->kept_before);
    s_driven = change(context, true);
    vTaskDelay(pdMS_TO_TICKS(hold_ms));
    snapshot(s_now);
    pairs_scan(pairs, out->kept_during, sizeof out->kept_during);
    unsigned long long changed = pl_idle_changed(s_base, s_again, s_now, -1) & ~s_driven;
    change(context, false);
    s_driven = 0;
    vTaskDelay(pdMS_TO_TICKS(RAIL_RELEASE_MS));
    snapshot(s_now);
    unsigned long long stayed = pl_idle_changed(s_base, s_again, s_now, -1) & changed;
    pl_join_bits(out->changed, sizeof out->changed, changed);
    pl_join_bits(out->came_back, sizeof out->came_back, changed & ~stayed);
    out->returned = !stayed;
}

typedef struct {
    const int *pins, *levels;
    int count;
    const char *tag;
    unsigned long long driven;
} step_group_t;

/* probe_change_t for a GPIO group: drive it checked, or let it go. */
static unsigned long long step_group_change(void *context, bool apply)
{
    step_group_t *group = context;
    if (!apply) {
        probe_release(group->pins, group->count);
        probe_emitf("{\"t\":\"released\"}");
        return 0;
    }
    char list[64];
    pl_join_ints(list, sizeof list, group->pins, group->count);
    probe_emitf("{\"t\":\"driving\",\"pins\":[%s],\"how\":\"drive\",\"ma\":5,\"checked\":true,\"why\":\"step %s\"}",
                list, group->tag);
    group->driven = 0;
    for (int index = 0; index < group->count; index++) {
        group->driven |= probe_drive_checked(group->pins[index], group->levels[index]) ? 1ULL << group->pins[index] : 0;
    }
    return group->driven;
}

/* One group held, read, scanned, let go and read again; `tag` names it in the record. */
static void step_run(const step_t *step, const int *pins, const int *levels, int count, const char *tag)
{
    step_group_t group = {pins, levels, count, tag, 0};
    probe_effect_t effect;
    char drove[64], asked[STEP_GROUP_MAX * 6], pairs[PROBE_PAIRS_MAX * 10];
    probe_effect_measure(&step->pairs, step->hold_ms, step_group_change, &group, &effect);
    pl_join_bits(drove, sizeof drove, group.driven);
    asked[0] = '\0';
    for (int index = 0; index < count; index++) {
        size_t used = strlen(asked);
        snprintf(asked + used, sizeof asked - used, "%s%d:%d", index ? "," : "", pins[index], levels[index]);
    }
    probe_pairs_json(&step->pairs, pairs, sizeof pairs);
    probe_emitf("{\"t\":\"step\",\"group\":\"%s\",\"asked\":\"%s\",\"drove\":[%s],\"hold_ms\":%d,\"pairs\":[%s],"
                "\"changed\":[%s],\"came_back\":[%s],\"returned\":%s,\"kept_before\":[%s],\"kept_during\":[%s]}",
                tag, asked, drove, step->hold_ms, pairs, effect.changed, effect.came_back,
                effect.returned ? "true" : "false", effect.kept_before, effect.kept_during);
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

/* ---- touchrst: a touch reset candidate pulsed with a GT911's INT strap, then the pair scanned ----------- */
/* @req HW-85 begin */

#define RESET_LOW_MS      10   /* INT settled, RST low, before the rise */
#define RESET_AFTER_MS   200   /* INT held after the rise: the GT911 latches its address and boots */

typedef struct {
    int reset, interrupt, level;
    probe_pairs_t pairs;
} touch_reset_t;

static bool touch_reset_word(void *target, const char *key, char *value)
{
    touch_reset_t *job = target;
    return !strcmp(key, "rst") ? (job->reset = atoi(value)) >= 0
         : !strcmp(key, "int") ? (job->interrupt = atoi(value)) >= 0
         : !strcmp(key, "level") ? (job->level = atoi(value)) == 0 || job->level == 1
         : !strcmp(key, "pair") ? probe_pairs_parse(&job->pairs, value) && job->pairs.count == 1 : false;
}

/* `rst=G pair=SDA/SCL [int=G] [level=0|1]`; false on anything else. */
static bool touch_reset_parse(touch_reset_t *job, char *words)
{
    *job = (touch_reset_t) {.reset = -1, .interrupt = -1};
    return probe_words_parse(words, touch_reset_word, job) && job->reset >= 0 && job->pairs.count == 1
           && job->reset != job->interrupt;
}

/* `touchrst rst=G pair=SDA/SCL [int=G] [level=0|1]`: the server's reset candidate, pulsed with the strap timing. */
void probe_touch_reset_command(char *words)
{
    touch_reset_t job;
    if (!touch_reset_parse(&job, words) || probe_safe_mode() || probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: touchrst rst=G pair=SDA/SCL [int=G] [level=0|1] - two "
                    "different pins, one pair, not while a panel is up or in safe mode\"}");
        return;
    }
    for (int gpio = job.reset, which = 0; which < 2; gpio = job.interrupt, which++) {
        const char *why = gpio < 0 ? NULL : probe_step_pin_refused(gpio, &job.pairs);
        if (why) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"touchrst refused: GPIO %d is %s\",\"pin\":%d}", gpio, why, gpio);
            return;
        }
    }
    bool strapped = job.interrupt < 0 || probe_drive_checked(job.interrupt, job.level);
    bool pulsed = strapped && probe_drive_checked(job.reset, 0);
    vTaskDelay(pdMS_TO_TICKS(RESET_LOW_MS));
    if (pulsed) {
        gpio_set_level(job.reset, 1);
    }
    vTaskDelay(pdMS_TO_TICKS(RESET_AFTER_MS));
    if (job.interrupt >= 0) {
        probe_release_one(job.interrupt);
    }
    int kept = pulsed ? probe_i2c_scan_pair(job.pairs.pins[0][0], job.pairs.pins[0][1]) : -1;
    probe_release_one(job.reset);
    probe_emitf("{\"t\":\"touch_reset\",\"rst\":%d,\"int\":%d,\"int_level\":%d,\"selects\":\"%s\",\"pulsed\":%s,"
                "\"sda\":%d,\"scl\":%d,\"kept\":%d}", job.reset, job.interrupt, job.level,
                job.interrupt < 0 ? "none" : job.level ? "0x14" : "0x5D", pulsed ? "true" : "false",
                job.pairs.pins[0][0], job.pairs.pins[0][1], kept);
}
/* @req end */
