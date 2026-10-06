/* @req DEV-27. A user of the task watchdog, whose timer group WDT resets the chip in hardware (stage 1) even
 * when the panic handler that stage 0 starts cannot run, so nothing the supervised code does can stop the reset. */
#include "panel_wdog.h"

#ifdef ESP_PLATFORM

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#ifndef PANEL_WDOG_TIMEOUT_MS
#define PANEL_WDOG_TIMEOUT_MS (5 * 60 * 1000)
#endif
#define TIMEOUT_MS PANEL_WDOG_TIMEOUT_MS
#define FEED_US    (TIMEOUT_MS * 100LL)   /* a tenth of the timeout: 30 s */

static const char *TAG = "wdog";
static esp_task_wdt_user_handle_t s_user;
static volatile bool s_mqtt;
static volatile int64_t s_fed_us;

static void feed(void)
{
    esp_task_wdt_reset_user(s_user);
    s_fed_us = esp_timer_get_time();
}

#ifdef PANEL_CRASH_TEST
/* Test builds only: WDOG hang|netstall block the main loop|lwIP's tcpip thread for good; state|fire are the QEMU proof. */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/tcpip.h"

bool cap_control_register(const char *prefix, bool (*fn)(const char *line)) __attribute__((weak));
static volatile bool s_hang;
void task_wdt_timeout_abort(bool current_core);

static void block(void *arg)
{
    (void) arg;
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

static bool wdog_verb(const char *line)
{
    const char *how = line + 4;
    while (*how == ' ') {
        how++;
    }
    printf("@@WDOG %s\n", how);
    if (!strcmp(how, "hang")) {
        s_hang = true;
    } else if (!strcmp(how, "netstall")) {
        tcpip_try_callback(block, NULL);
    } else if (!strcmp(how, "state")) {
        printf("@@WDOG {\"mode\":\"%s\",\"age_ms\":%lld,\"timeout_ms\":%d}\n", s_mqtt ? "mqtt" : "loop",
               (long long) ((esp_timer_get_time() - s_fed_us) / 1000), TIMEOUT_MS);
    } else if (!strcmp(how, "fire")) {
        /* QEMU's timer-group WDT never expires, so this runs the expiry's own IDF path - only once it is due. */
        if (esp_timer_get_time() - s_fed_us >= TIMEOUT_MS * 1000LL) {
            task_wdt_timeout_abort(true);
        }
        printf("@@WDOG not due\n");
    }
    fflush(stdout);
    return true;
}
#endif

void panel_wdog_start(void)
{
    esp_task_wdt_config_t c = {
        .timeout_ms = TIMEOUT_MS,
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
#if CONFIG_ESP_TASK_WDT_INIT
    esp_err_t e = esp_task_wdt_reconfigure(&c);
#else
    esp_err_t e = esp_task_wdt_init(&c);   /* the QEMU bench (sdkconfig.qemu) leaves it uninitialised */
#endif
    if (e == ESP_OK) {
        e = esp_task_wdt_add_user("liveness", &s_user);
    }
    if (e != ESP_OK) {
        s_user = NULL;
        ESP_LOGE(TAG, "The liveness watchdog could not start (%s).", esp_err_to_name(e));
        return;
    }
    feed();
#ifdef PANEL_CRASH_TEST
    if (cap_control_register) {
        cap_control_register("WDOG", wdog_verb);
    }
#endif
    ESP_LOGI(TAG, "The liveness watchdog resets this panel after %d s without a feed.", TIMEOUT_MS / 1000);
}

void panel_wdog_tick(void)
{
#ifdef PANEL_CRASH_TEST
    while (s_hang) {
        vTaskDelay(portMAX_DELAY);
    }
#endif
    if (s_user && !s_mqtt && esp_timer_get_time() - s_fed_us >= FEED_US) {
        feed();
    }
}

void panel_wdog_mqtt_event(void)
{
    if (!s_user) {
        return;
    }
    if (!s_mqtt) {
        s_mqtt = true;
        ESP_LOGI(TAG, "MQTT is up, so from now on only MQTT events feed the liveness watchdog.");
    }
    feed();
}

const char *panel_wdog_cause(void)
{
    if (!s_user || esp_timer_get_time() - s_fed_us < TIMEOUT_MS * 500LL) {
        return NULL;   /* fed in the last half timeout: an idle task starved, not this user */
    }
    return s_mqtt ? "The MQTT link went silent." : "The main loop stopped.";
}

#else  /* !ESP_PLATFORM: the host tier has no task watchdog. */

void panel_wdog_start(void) {}
void panel_wdog_tick(void) {}
void panel_wdog_mqtt_event(void) {}
const char *panel_wdog_cause(void) { return 0; }

#endif
