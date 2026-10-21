/* @req PWR-9. The ordered sleep and pad calls of the registry equal what power_sleep.c's arm_wake_sources made before it, for the keys of
 * three_keys-og-75 and nm-epd-420 and others, on the S3, the C3 and a chip with no pad wake; and the wake's cause names the key.
 *
 *     for chip in ESP32S3 ESP32C3 ESP32P4; do cc -Wall -Wextra -Werror -DESP_PLATFORM=1 -DPANEL_SIM=0 -DCONFIG_IDF_TARGET_$chip=1 \
 *        -o test_wake_golden_$chip test_wake_golden.c ../main/panel_wake.c ../main/wake_source.c ../main/board_wake.c \
 *        -Iwake_shim -I../main && ./test_wake_golden_$chip; done
 *     (the S3 once more with -DBOARD_WAKE_PAD_SELFTEST=1)
 */
#include <stdio.h>
#include <string.h>

#include "driver/rtc_io.h"
#include "board_wake.h"
#include "esp_bit_defs.h"
#include "esp_sleep.h"
#include "panel_wake.h"
#include "power_state.h"
#include "sdkconfig.h"

char wake_trace_text[4096];
uint32_t wake_trace_causes;
uint64_t wake_trace_pad_status;

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

#if CONFIG_IDF_TARGET_ESP32S3
#define HIGHEST_PAD 21
#elif CONFIG_IDF_TARGET_ESP32C3
#define HIGHEST_PAD 5
#else
#define HIGHEST_PAD (-1)
#endif

/* power_wake_keys, as it was before the registry. */
static uint32_t old_wake_keys(const int keys[POWER_KEY_SLOTS])
{
    uint32_t mask = 0;
    for (int slot = 0; slot < POWER_KEY_SLOTS; slot++)
        if (keys[slot] >= 0 && keys[slot] <= HIGHEST_PAD) mask |= 1u << keys[slot];
    return mask;
}

/* arm_wake_sources, as it was before the registry (power_sleep.c), verbatim apart from the key mask being passed in. */
static void old_arm_wake_sources(uint32_t s_wake_keys, uint32_t seconds)
{
    esp_sleep_enable_timer_wakeup((uint64_t) seconds * 1000000ULL);
    if (!s_wake_keys) return;
    for (int gpio = 0; gpio < 32; gpio++) {
        if (!(s_wake_keys & (1u << gpio))) continue;
#if CONFIG_IDF_TARGET_ESP32S3
        rtc_gpio_init((gpio_num_t) gpio);
        rtc_gpio_set_direction((gpio_num_t) gpio, RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pulldown_dis((gpio_num_t) gpio);
        rtc_gpio_pullup_en((gpio_num_t) gpio);
#elif CONFIG_IDF_TARGET_ESP32C3
        gpio_pullup_en((gpio_num_t) gpio);
        gpio_hold_en((gpio_num_t) gpio);
#endif
    }
#if CONFIG_IDF_TARGET_ESP32S3
    esp_sleep_enable_ext1_wakeup_io(s_wake_keys, ESP_EXT1_WAKEUP_ANY_LOW);
#elif CONFIG_IDF_TARGET_ESP32C3
    esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(s_wake_keys, ESP_GPIO_WAKEUP_GPIO_LOW);
#endif
}

static void same_calls_as_before(const int keys[POWER_KEY_SLOTS], uint32_t seconds, bool below_floor, const char *what)
{
    wake_trace_text[0] = 0;
    old_arm_wake_sources(old_wake_keys(keys), seconds);
    char before[sizeof wake_trace_text];
    strcpy(before, wake_trace_text);
    wake_trace_text[0] = 0;
    panel_wake_start(keys, "");
    wake_trace_text[0] = 0;
    bool may_sleep = panel_wake_arm_deep(seconds, below_floor, "");
    char message[200];
    snprintf(message, sizeof message, "%s: the calls equal arm_wake_sources'", what);
    ok(!strcmp(before, wake_trace_text) && may_sleep, message);
    if (strcmp(before, wake_trace_text)) printf("--- before\n%s--- after\n%s---\n", before, wake_trace_text);
    snprintf(message, sizeof message, "%s: the key mask is power_wake_keys'", what);
    ok(panel_wake_key_mask() == old_wake_keys(keys), message);
}

static const int three_keys[POWER_KEY_SLOTS] = { 2, 3, 5, -1, -1, -1 };      /* trmnl-og-75: mask 0x2C */
static const int nm_epd[POWER_KEY_SLOTS] = { 45, 0, -1, -1, -1, -1 };        /* nm-epd-420: GPIO 45 is no RTC pad */
static const int none[POWER_KEY_SLOTS] = { -1, -1, -1, -1, -1, -1 };

static void arms_like_before(void)
{
    const int edge[POWER_KEY_SLOTS] = { 21, 5, 22, 0, -1, -1 };         /* the S3's last pad and the one past it */
    const int doubled[POWER_KEY_SLOTS] = { 5, 5, 3, -1, -1, -1 };
    same_calls_as_before(three_keys, 900, false, "three_keys-og-75 keys");
    same_calls_as_before(nm_epd, 3600, false, "nm-epd-420 keys");
    same_calls_as_before(none, 600, false, "no keys");
    same_calls_as_before(edge, 60, false, "edge pads");
    same_calls_as_before(doubled, 120, false, "a key twice");
    same_calls_as_before(three_keys, 86400, true, "below the battery floor");
    panel_wake_start(three_keys, "");
    wake_trace_text[0] = 0;
    panel_wake_arm_deep(900, true, "");
    ok(strstr(wake_trace_text, "esp_sleep_enable_timer_wakeup 86400000000\n") == wake_trace_text, "below the floor the timer is the long one, whatever interval was asked");
    wake_trace_text[0] = 0;
    panel_wake_start(nm_epd, "");
#if CONFIG_IDF_TARGET_ESP32S3
    ok(strstr(wake_trace_text, "(GPIO 45) is not a wake source: pad_not_deep") != NULL, "the USER key is refused with the rule, not dropped in silence");
#endif
}

/* The same keys as a wake= line: the calls are those the keys made, and a pad the line does not list for deep sleep is not refused. */
static void a_wake_line_arms_like_the_keys(void)
{
    const struct { const char *line; const int *keys; } cases[] = {
        { "prev.g.2.l.u.od.c,next.g.3.l.u.od.c,act.g.5.l.u.od.c", three_keys },
        { "step.g.45.e.n.o.c,act.g.0.l.u.od.c", nm_epd },
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        wake_trace_text[0] = 0;
        old_arm_wake_sources(old_wake_keys(cases[index].keys), 900);
        char before[sizeof wake_trace_text];
        strcpy(before, wake_trace_text);
        wake_trace_text[0] = 0;
        panel_wake_start(none, cases[index].line);
        ok(!strstr(wake_trace_text, "is not a wake source"), "a line lists only what it means: nothing is refused");
        wake_trace_text[0] = 0;
        panel_wake_arm_deep(900, false, "");
        ok(!strcmp(before, wake_trace_text), "a wake= line makes the calls its keys made");
        ok(panel_wake_key_mask() == old_wake_keys(cases[index].keys), "and registers the same pads");
    }
    wake_trace_text[0] = 0;
    panel_wake_start(three_keys, "x.g.45.l.u.d.c");
#if CONFIG_IDF_TARGET_ESP32S3
    ok(strstr(wake_trace_text, "x (GPIO 45) is not a wake source: pad_not_deep") != NULL && panel_wake_key_mask() == 0,
       "a line wins over the keys, and a pad it lists for deep sleep that cannot wake is refused with the rule");
#endif
}

static void the_cause_names_the_key(void)
{
    const int three_keys[POWER_KEY_SLOTS] = { 2, 3, 5, -1, -1, -1 };
    const char *source = "x";
    int pin = 0;
    panel_wake_start(three_keys, "");
    wake_trace_causes = BIT(ESP_SLEEP_WAKEUP_TIMER);
    ok(panel_wake_cause(&source, &pin) == POWER_WAKE_TIMER && source == NULL, "a timer wake names no key");
    wake_trace_causes = 0;
    ok(panel_wake_cause(&source, &pin) == POWER_WAKE_TIMER && source == NULL, "no cause is the timer's, as before");
#if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32C3
#if CONFIG_IDF_TARGET_ESP32S3
    wake_trace_causes = BIT(ESP_SLEEP_WAKEUP_EXT1);
#else
    wake_trace_causes = BIT(ESP_SLEEP_WAKEUP_GPIO);
#endif
    wake_trace_pad_status = 1ull << 5;
    ok(panel_wake_cause(&source, &pin) == POWER_WAKE_KEY && source && !strcmp(source, "k2") && pin == 5, "a wake on pad 5 is a key wake by the third key");
    wake_trace_pad_status = (1ull << 3) | (1ull << 5);
    ok(panel_wake_cause(&source, &pin) == POWER_WAKE_KEY && !strcmp(source, "k1") && pin == 3, "two pads at once: the first in key order");
    wake_trace_pad_status = 1ull << 9;
    ok(panel_wake_cause(&source, &pin) == POWER_WAKE_KEY && source == NULL, "a key wake on a pad nobody registered is still a key wake");
    wake_trace_causes |= BIT(ESP_SLEEP_WAKEUP_TIMER);
    wake_trace_pad_status = 1ull << 2;
    ok(panel_wake_cause(&source, &pin) == POWER_WAKE_KEY && !strcmp(source, "k0"), "a key and the timer together: the key");
    panel_wake_start(three_keys, "prev.g.2.l.u.od.c,next.g.3.l.u.od.c,act.g.5.l.u.od.c");
    wake_trace_pad_status = 1ull << 5;
    ok(panel_wake_cause(&source, &pin) == POWER_WAKE_KEY && source && !strcmp(source, "act") && pin == 5, "with a wake= line the cause is named by the line's id");
#endif
}

#ifdef BOARD_WAKE_PAD_SELFTEST
static void the_self_test_can_fail(void)
{
    ok(board_wake_selftest(0x3fffffull) == 0, "the S3 table agrees with the IDF's pad answer");
    ok(board_wake_selftest(0x1fffffull) == 1, "a table missing a pad is one difference");
    ok(board_wake_selftest(0x7fffffull) == 1, "a table with a pad too many is one difference");
}
#endif

/* @req PWR-3: a source the owner switched off is not armed, and the report names only what is. */
static void switched_off_sources_stay_unarmed(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    char allowed[80];
    panel_wake_start(none, "prev.g.2.l.u.od.c,next.g.3.l.u.od.c,act.g.5.l.u.od.c");
    ok(panel_wake_allowed(false, "next,nope", allowed, sizeof allowed) && !strcmp(allowed, "prev,act"), "wake_off leaves next out of what is allowed");
    wake_trace_text[0] = 0;
    old_arm_wake_sources(old_wake_keys(three_keys) & ~(1u << 3), 900);
    char before[sizeof wake_trace_text];
    strcpy(before, wake_trace_text);
    wake_trace_text[0] = 0;
    panel_wake_arm_deep(900, false, "next,nope");
    ok(!strncmp(before, wake_trace_text, strlen(before)), "and from the calls: the pads of prev and act only");
    ok(strstr(wake_trace_text, "next is not armed: disabled") != NULL, "the switched-off source is said");
    ok(panel_wake_allowed(false, "", allowed, sizeof allowed) && !strcmp(allowed, "prev,next,act"), "with nothing off every source is allowed");
    ok(!panel_wake_allowed(false, "", allowed, 6) && !allowed[0], "a buffer too small gets false and nothing");
#endif
}

int main(void)
{
    arms_like_before();
    a_wake_line_arms_like_the_keys();
    switched_off_sources_stay_unarmed();
    the_cause_names_the_key();
#ifdef BOARD_WAKE_PAD_SELFTEST
    the_self_test_can_fail();
#endif
    printf("test_wake_golden: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
