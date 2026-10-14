/* @req OTA-11
 * @req OTA-13
 *
 * The app's half of chain-loading: `CHAIN <order>` on the control channel
 * (any way in - the broker's dn/ctrl, the serial door, the bench) and the
 * store channel's install on a chain-load table both end here, in an order in
 * NVS and otadata pointing at the loader.
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "chainload.h"
#include "panel.h"
#include "store_url.h"

static const char *TAG = "chain";
static bool s_ordered;   /* an order stored this boot: the console takes CHAIN before panel_chain_boot() runs */

static bool admit(const chain_order_t *o, char *why, size_t n)
{
    if (o->src == CHAIN_SRC_URL && !store_fw_url_ok(o->url, why, n)) {
        return false;
    }
#if CHAIN_HAS_TOPIC
    if (o->src == CHAIN_SRC_TOPIC && !chain_push_ok()) {
        snprintf(why, n, "a broker-topic image needs an approved board (dn/ota/approve), the same gate as a push");
        return false;
    }
#endif
    if (o->version[0] && store_version_older(o->version, panel_ota_running_version())) {
        snprintf(why, n, "%s is older than the running %s", o->version, panel_ota_running_version());
        return false;
    }
    return true;
}

static bool panel_chain_order(const chain_order_t *o, char *why, size_t n)
{
    if (!admit(o, why, n)) {
        return false;
    }
    if (chain_handover(o, why, n) != ESP_OK) {
        return false;
    }
    s_ordered = true;
    ESP_LOGW(TAG, "order stored, otadata points at the loader: restarting into it");
    return true;
}

void panel_chain_restart(void)
{
    vTaskDelay(pdMS_TO_TICKS(1500));   /* lets the reply leave over the broker first */
    esp_restart();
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
        snprintf(out, n, "@@CHAIN {\"layout\":\"%s\",\"app_bytes\":%u,\"topic\":%s}\n",
                 chain ? "chain" : "none", chain ? (unsigned) app->size : 0u,
                 CHAIN_HAS_TOPIC ? "true" : "false");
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
