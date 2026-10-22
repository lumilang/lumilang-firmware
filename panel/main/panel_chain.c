/* @req OTA-11
 * @req OTA-13
 * @req OTA-15
 * @req OTA-2
 *
 * The app's half of chain-loading: `CHAIN <order>` on the control channel
 * (any way in - the broker's dn/ctrl, the serial door, the bench) and the
 * store channel's install on a chain-load table both end here, in an order in
 * NVS and otadata pointing at the loader. `LOADER <order>` writes the loader
 * itself into the loader slot, replacing the probe a first flash left there.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "chainload.h"
#include "panel.h"
#include "panel_outputs_esp.h"
#include "store_url.h"

static const char *TAG = "chain";
static bool s_ordered;   /* an order stored this boot: the console takes CHAIN before panel_chain_boot() runs */

static bool admit(const chain_order_t *order, char *why, size_t why_size)
{
    if (order->src == CHAIN_SRC_URL && !store_fw_url_ok(order->url, why, why_size)) {
        return false;
    }
#if CHAIN_HAS_TOPIC
    if (order->src == CHAIN_SRC_TOPIC && !chain_push_ok()) {
        snprintf(why, why_size, "a broker-topic image needs an approved board (dn/ota/approve), the same gate as a push");
        return false;
    }
#endif
    if (order->version[0] && store_version_older(order->version, panel_ota_running_version())) {
        snprintf(why, why_size, "%s is older than the running %s", order->version, panel_ota_running_version());
        return false;
    }
    return true;
}

static bool panel_chain_order(const chain_order_t *order, char *why, size_t why_size)
{
    if (!admit(order, why, why_size)) {
        return false;
    }
    panel_ota_floor_raise();
    if (chain_handover(order, why, why_size) != ESP_OK) {
        return false;
    }
    s_ordered = true;
    ESP_LOGW(TAG, "order stored, otadata points at the loader: restarting into it");
    return true;
}

void panel_chain_restart(void)
{
    vTaskDelay(pdMS_TO_TICKS(1500));   /* lets the reply leave over the broker first */
    panel_restart_planned();
}

bool panel_chain_table(void)
{
    return chain_layout(NULL, NULL);
}

bool panel_chain_install(const char *version, const char *url)
{
    chain_order_t o = { .src = CHAIN_SRC_URL };
    char why[200] = "the image url is longer than an order holds";
    snprintf(o.url, sizeof(o.url), "%s", url);
    snprintf(o.version, sizeof(o.version), "%s", version);
    if (strlen(url) >= sizeof(o.url) || !panel_chain_order(&o, why, sizeof(why))) {
        ESP_LOGW(TAG, "store install refused: %s", why);
        return false;
    }
    return true;
}

/* `CHAIN` with no order reports; with one naming this board (`self`, as RESTART asks), stores it. */
bool panel_chain_verb(const char *args, const char *self, char *out, size_t n)
{
    while (*args == ' ') {
        args++;
    }
    const esp_partition_t *loader, *app;
    if (!*args) {
        bool chain = chain_layout(&loader, &app);
        char held[CHAIN_VER_MAX], held_version[CHAIN_VER_MAX];
        chain_loader_held(held, held_version);
        snprintf(out, n, "@@CHAIN {\"layout\":\"%s\",\"app_bytes\":%u,\"topic\":%s,\"loader\":\"%s\","
                 "\"loader_version\":\"%s\"}\n", chain ? "chain" : "none", chain ? (unsigned) app->size : 0u,
                 CHAIN_HAS_TOPIC ? "true" : "false", held, held_version);
        return false;
    }
    chain_order_t o;
    char why[200];
    bool ok = chain_order_parse(args, &o, why, sizeof(why));
    if (ok && strcmp(o.board, self)) {
        snprintf(why, sizeof(why), "an order names the board it is for, and this one is %.32s: board=%.32s", self, self);
        ok = false;
    }
    if (!ok || !panel_chain_order(&o, why, sizeof(why))) {
        snprintf(out, n, "@@ERR CHAIN %s\n", why);
        return false;
    }
    snprintf(out, n, "@@CHAIN {\"stored\":true,\"restarting\":true}\n");
    return true;
}

/* At boot: what the loader last did, said once; an order still pending means the loader never ran. */
void panel_chain_boot(void)
{
    char last[200];
    if (chain_last_take(last, sizeof(last))) {
        ESP_LOGW(TAG, "loader: %s", last);
    }
    chain_order_t o;
    char why[160];
    if (!s_ordered && chain_order_load(&o, why, sizeof(why)) == ESP_OK) {
        chain_order_clear();
        ESP_LOGW(TAG, "an order was pending and the app booted instead of the loader: is the loader slot empty? order dropped");
    }
}

bool panel_chain_loader(char project[32], char version[32])
{
    if (!chain_layout(NULL, NULL)) {
        return false;
    }
    chain_loader_held(project, version);
    return true;
}

#define LOADER_STACK 8192   /* the OTA task's: the same esp_http_client and TLS depth */

static void loader_progress(uint32_t done, uint32_t total)
{
    ESP_LOGW(TAG, "loader install: %u%% (%u/%u)", (unsigned) ((uint64_t) done * 100 / total), (unsigned) done,
             (unsigned) total);
}

/* The fetch takes tens of seconds, so it runs here and not on the control channel's task. */
static void loader_task(void *argument)
{
    chain_order_t *order = argument;
    const esp_partition_t *loader;
    char why[200];
    chain_layout(&loader, NULL);
    bool installed = chain_fetch_url(loader, order, loader_progress, why, sizeof(why));
    unsigned spare = (unsigned) uxTaskGetStackHighWaterMark(NULL);
    if (installed) {
        ESP_LOGW(TAG, "loader install: %s is in the loader slot, otadata untouched (stack: %u of %u never used)", why,
                 spare, (unsigned) LOADER_STACK);
    } else {
        ESP_LOGW(TAG, "loader install failed: %s (stack: %u of %u never used)", why, spare, (unsigned) LOADER_STACK);
    }
    free(order);
    panel_ota_release();
    vTaskDelete(NULL);
}

/* Everything that can refuse a LOADER before the flash is claimed. */
static bool loader_admit(const char *args, const char *self, chain_order_t *order, char *why, size_t why_size)
{
    const esp_partition_t *loader;
    if (!chain_loader_order_parse(args, order, why, why_size) || !store_fw_url_ok(order->url, why, why_size)) {
        return false;
    }
    if (strcmp(order->board, self)) {
        snprintf(why, why_size, "an order names the board it is for, and this one is %.32s: board=%.32s", self, self);
        return false;
    }
    if (!chain_layout(&loader, NULL)) {
        snprintf(why, why_size, "this board has no loader slot: its partition table is not a chain-load table");
        return false;
    }
    if (!chain_slot_writable(loader == esp_ota_get_running_partition(), panel_ota_unconfirmed(), why, why_size)) {
        return false;
    }
    if (!panel_wifi_is_connected()) {
        snprintf(why, why_size, "no network yet");
        return false;
    }
    return true;
}

void panel_loader_verb(const char *args, const char *self, char *out, size_t out_size)
{
    char why[200] = "no memory for the order";
    chain_order_t *order = malloc(sizeof(*order));
    bool ok = order && loader_admit(args, self, order, why, sizeof(why));
    if (ok && !panel_ota_claim()) {
        snprintf(why, sizeof(why), "an update is writing flash already");
        ok = false;
    }
    if (ok) {
        snprintf(out, out_size, "@@LOADER {\"installing\":\"%s\"}\n", order->version);
        if (xTaskCreate(loader_task, "loader_install", LOADER_STACK, order, 4, NULL) == pdPASS) {
            return;
        }
        panel_ota_release();
        snprintf(why, sizeof(why), "could not start the install task");
    }
    free(order);
    snprintf(out, out_size, "@@ERR LOADER %s\n", why);
}
