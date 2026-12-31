/* @req DEV-27 @req DEV-41 @req HW-196. The lapse is judged in the display loop, since a stopped loop is the task watchdog's to reset. */
#include "panel_wdog.h"

#ifdef ESP_PLATFORM

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "control_lapse.h"
#include "pass_gauge.h"
#include "crash_report.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "sdkconfig.h"

/* One timeout serves every subscriber, so this is also how long a starved idle task waits. */
#define UI_STALL_MS 30000   /* until the passes the field shows (up/health disp_pass_ms) allow a tighter one */
#define CONTROL_LAPSE_MS (5 * 60 * 1000)

#define TRIAL_START_SECONDS 30   /* the display's start, on top of the time the glass is asked */

static const char *TAG = "wdog";
static bool s_started;
static volatile uint32_t s_pass_ms;
static control_lapse_t s_control;
static pass_gauge_t s_gauge;
static volatile uint32_t s_lapse_ms = CONTROL_LAPSE_MS;   /* only a test build changes it */

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

#ifdef PANEL_CRASH_TEST
/* Test builds only: WDOG hang|spin|state|lapse <ms>|display <0|1|2|3>|fire; fire runs the expiry's IDF path, as QEMU delivers no timer interrupt. */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "screen_confirm.h"
bool cap_control_register(const char *prefix, bool (*fn)(const char *line)) __attribute__((weak));
static volatile bool s_hang, s_spin;
void task_wdt_timeout_abort(bool current_core);

static bool wdog_verb(const char *line)
{
    const char *how = line + 4;
    while (*how == ' ') {
        how++;
    }
    printf("@@WDOG %s\n", how);
    if (!strcmp(how, "hang")) {
        s_hang = true;
    } else if (!strcmp(how, "spin")) {
        s_spin = true;
    } else if (!strncmp(how, "lapse ", 6)) {
        s_lapse_ms = (uint32_t) strtoul(how + 6, NULL, 10);
    } else if (!strncmp(how, "display ", 8)) {
        panel_nvs_byte_set("crash", "display", (uint8_t) atoi(how + 8));   /* main.c's bench_display_start() */
    } else if (!strcmp(how, "state")) {
        printf("@@WDOG {\"taken\":%s,\"since_ms\":%u,\"lapse_ms\":%u,\"pass_age_ms\":%u}\n", s_control.taken ? "true" : "false",
               (unsigned) (now_ms() - s_control.last_ms), (unsigned) s_lapse_ms, (unsigned) (now_ms() - s_pass_ms));
    } else if (!strcmp(how, "fire")) {
        if (now_ms() - s_pass_ms >= UI_STALL_MS) {
            task_wdt_timeout_abort(true);
        }
        printf("@@WDOG not due\n");
    }
    fflush(stdout);
    return true;
}

static void stall_if_asked(void)
{
    while (s_hang) {
        vTaskDelay(portMAX_DELAY);
    }
    while (s_spin) {
    }
}
#endif

/* The task watchdog as the display loop wants it; the trial guard may have started it first, so a started one is reconfigured. */
static esp_err_t watchdog_configure(void)
{
    esp_task_wdt_config_t config = {
        .timeout_ms = UI_STALL_MS,
        .idle_core_mask = 0
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
                          | 1
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
                          | 2
#endif
        ,
        .trigger_panic = true,
    };
    return esp_task_wdt_status(NULL) == ESP_ERR_INVALID_STATE ? esp_task_wdt_init(&config) : esp_task_wdt_reconfigure(&config);
}

#if PANEL_SIM
#define BOOT_GUARD_SECONDS 60   /* the bench's: a QEMU run sees it without five minutes */
#else
#define BOOT_GUARD_SECONDS (5 * 60)
#endif
static esp_timer_handle_t s_boot_guard;

static void boot_overdue(void *unused)
{
    (void) unused;
    crash_report_restart("the start did not finish");
}

void panel_boot_guard_start(void)
{
    const esp_timer_create_args_t timer = {.callback = boot_overdue, .name = "boot"};
    if (esp_timer_create(&timer, &s_boot_guard) == ESP_OK) {
        esp_timer_start_once(s_boot_guard, BOOT_GUARD_SECONDS * 1000000ULL);
    }
}

void panel_boot_guard_stop(void)
{
    if (s_boot_guard) {
        esp_timer_stop(s_boot_guard);
        esp_timer_delete(s_boot_guard);
        s_boot_guard = NULL;
    }
}

static esp_timer_handle_t s_guard;
static esp_task_wdt_user_handle_t s_guard_user;
static int64_t s_guard_end_us;

/* The timer task, not the display's: it ends the trial however far the display got. */
static void guard_tick(void *guard_seconds)
{
    if (esp_timer_get_time() >= s_guard_end_us) {
        ESP_LOGW(TAG, "board settings on trial: no verdict in %d s, restarting to put the old ones back", (int) (intptr_t) guard_seconds);
        crash_report_restart("trial: no verdict");   /* a fault's restart, not a planned one: no output is restored */
    }
    esp_task_wdt_reset_user(s_guard_user);
}

void panel_trial_guard_start(int asked_seconds)
{
    int seconds = TRIAL_START_SECONDS + asked_seconds;
    const esp_timer_create_args_t timer = {.callback = guard_tick, .arg = (void *) (intptr_t) seconds, .name = "trial"};
    if (s_guard) {
        return;
    }
    if (watchdog_configure() == ESP_OK && esp_timer_create(&timer, &s_guard) == ESP_OK) {
        if (esp_task_wdt_add_user("trial", &s_guard_user) == ESP_OK) {
            s_guard_end_us = esp_timer_get_time() + (int64_t) seconds * 1000000;
            esp_timer_start_periodic(s_guard, 1000 * 1000);
            return;
        }
        esp_timer_delete(s_guard);
        s_guard = NULL;
    }
    ESP_LOGE(TAG, "The trial guard could not start: a hang before the display's own watchdog is not caught.");
}

void panel_trial_guard_stop(void)
{
    if (s_guard) {
        esp_timer_stop(s_guard);
        esp_timer_delete(s_guard);
        esp_task_wdt_delete_user(s_guard_user);
        s_guard = NULL;
    }
}

void panel_wdog_start(void)
{
    esp_err_t result = watchdog_configure();
    if (result == ESP_OK) {
        result = esp_task_wdt_add(NULL);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "The display watchdog could not start (%s).", esp_err_to_name(result));
        return;
    }
    s_pass_ms = now_ms();
    s_started = true;
#ifdef PANEL_CRASH_TEST
    if (cap_control_register) {
        cap_control_register("WDOG", wdog_verb);
    }
#endif
    ESP_LOGI(TAG, "The display watchdog resets this panel after %d s without a pass of its loop.", UI_STALL_MS / 1000);
}

void panel_wdog_tick(void)
{
#ifdef PANEL_CRASH_TEST
    stall_if_asked();
#endif
    if (!s_started) {
        return;
    }
    s_pass_ms = now_ms();
    pass_gauge_note(&s_gauge, s_pass_ms);
    esp_task_wdt_reset();
    if (control_lapse_due(&s_control, s_pass_ms, s_lapse_ms)) {
        crash_report_restart("agent control lapsed");
    }
}

void display_pass_longest_ms(uint32_t *since_boot, uint32_t *recent)
{
    *since_boot = s_gauge.boot_max_ms;
    *recent = pass_gauge_recent_ms(&s_gauge);
}

void panel_agent_control_note(const char *line)
{
    control_lapse_see(&s_control, line, now_ms());
}

#if PANEL_UPDATE_CHANNEL
bool panel_agent_control_taken(void)
{
    return atomic_load_explicit(&s_control.taken, memory_order_acquire);
}
#endif

const char *panel_wdog_cause(void)
{
    if (!s_started || now_ms() - s_pass_ms < UI_STALL_MS / 2) {
        return NULL;   /* the loop passed in the last half timeout: an idle task starved, not the display task */
    }
    return "ui stalled";
}

#else  /* !ESP_PLATFORM: the host tier has no task watchdog. */

void panel_wdog_start(void) {}
void panel_boot_guard_start(void) {}
void panel_boot_guard_stop(void) {}
void panel_trial_guard_start(int asked_seconds) { (void) asked_seconds; }
void panel_trial_guard_stop(void) {}
void panel_wdog_tick(void) {}
void panel_agent_control_note(const char *line) { (void) line; }
#if PANEL_UPDATE_CHANNEL
bool panel_agent_control_taken(void) { return false; }
#endif
void display_pass_longest_ms(uint32_t *since_boot, uint32_t *recent) { *since_boot = *recent = 0; }
const char *panel_wdog_cause(void) { return 0; }

#endif
