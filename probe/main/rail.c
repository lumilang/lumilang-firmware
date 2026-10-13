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
static int s_driven = -1;      /* never pulled while it is the pin under test */

static bool watched(int gpio)
{
    return gpio > 0 && gpio != s_driven && !probe_pin_is_dangerous(gpio)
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
    s_driven = gpio;
    snapshot(s_now);
    s_driven = -1;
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
/* @req end */
