/* @req OTA-11
 * @req OTA-12
 * @req OTA-13
 * @req OTA-4
 *
 * The chain loader. Booted when otadata points at the `loader` slot: the app
 * put it there to have an order carried out, the bootloader fell back here
 * because the app failed its probation or was damaged, or otadata is blank
 * (a fresh USB flash). It never writes its own slot, and points otadata at the
 * app only after the whole image is written and verified, so a power cut at
 * any moment boots this loader again.
 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "loader.h"
#include "store_url.h"

static const char *TAG = "loader";
static const esp_partition_t *s_loader, *s_app;

/* The app slot holds something the bootloader may run: never a slot the bootloader already gave up on. */
static bool app_bootable(char *why, size_t why_size)
{
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(s_app, &state) == ESP_OK
        && (state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED)) {
        esp_app_desc_t description;
        bool named = esp_ota_get_partition_description(s_app, &description) == ESP_OK;
        snprintf(why, why_size, "the app %.32s failed its probation and was rolled back", named ? description.version : "");
        return false;
    }
    esp_app_desc_t description;
    if (esp_ota_get_partition_description(s_app, &description) != ESP_OK) {
        snprintf(why, why_size, "the app slot is empty");
        return false;
    }
    return true;
}

/* The body into the sink, progress every 10 %. */
static bool stream(esp_http_client_handle_t client, uint32_t size, char *why, size_t why_size)
{
    static char block[4096];
    int last_percent = -1;
    while (sink_written() < size) {
        int received = esp_http_client_read(client, block, sizeof(block));
        if (received <= 0) {
            snprintf(why, why_size, "the download stopped at %u of %u bytes", (unsigned) sink_written(), (unsigned) size);
            sink_abort();
            return false;
        }
        if (!sink_write(block, (size_t) received, why, why_size)) {
            return false;
        }
        int percent = (int) ((uint64_t) sink_written() * 100 / size);
        if (percent / 10 != last_percent / 10) {
            last_percent = percent;
            say("%d%% (%u/%u)", percent, (unsigned) sink_written(), (unsigned) size);
        }
    }
    return true;
}

static bool fetch_url(const chain_order_t *order, char *why, size_t why_size)
{
    if (!store_fw_url_ok(order->url, why, why_size)) {
        return false;
    }
    esp_http_client_config_t client_config = {
        .url = order->url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 4096,
    };
    esp_http_client_handle_t client = esp_http_client_init(&client_config);
    if (!client) {
        snprintf(why, why_size, "no memory for an http client");
        return false;
    }
    bool ok = false;
    esp_err_t result = esp_http_client_open(client, 0);
    if (result != ESP_OK) {
        snprintf(why, why_size, "could not reach %.120s (%s)", order->url, esp_err_to_name(result));
        goto out;
    }
    int64_t content_length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        snprintf(why, why_size, "the server answered %d", status);
        goto out;
    }
    if (order->size && content_length > 0 && content_length != (int64_t) order->size) {
        snprintf(why, why_size, "the server offers %lld bytes, the order said %u", (long long) content_length, (unsigned) order->size);
        goto out;
    }
    uint32_t size = order->size ? order->size : (uint32_t) (content_length > 0 ? content_length : 0);
    if (!size) {
        snprintf(why, why_size, "no Content-Length and no size in the order: nothing bounds the write before the erase");
        goto out;
    }
    if (!sink_begin(s_app, size, why, why_size)) {
        goto out;
    }
    say("fetching %u bytes from %s", (unsigned) size, order->url);
    ok = stream(client, size, why, why_size);
out:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ok;
}

/* Carries out one order. True only once otadata points at a verified app. */
static bool carry_out(const chain_order_t *order, char *why, size_t why_size)
{
    bool got;
    if (order->src == CHAIN_SRC_URL) {
        got = fetch_url(order, why, why_size);
    }
#if CHAIN_HAS_TOPIC
    else if (order->src == CHAIN_SRC_TOPIC) {
        got = sink_begin(s_app, order->size, why, why_size) && link_fetch_topic(order, why, why_size);
    }
#endif
    else {
        snprintf(why, why_size, "this loader cannot fetch that source");
        return false;
    }
    return got && sink_end(order, why, why_size);
}

static void boot_app(const char *because)
{
    esp_err_t result = esp_ota_set_boot_partition(s_app);
    if (result == ESP_OK) {
        say("%s: booting the app", because);
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
    }
    say("the app slot does not validate (%s)", esp_err_to_name(result));
}

/* Installed: restart into the app, unless a newer order arrived while this one ran - then that one is next. */
static void finish(const chain_order_t *done, chain_order_t *next, const char *version)
{
    char why[160];
    if (chain_order_load(next, why, sizeof(why)) == ESP_OK && !chain_order_same(done, next)) {
        esp_ota_set_boot_partition(s_loader);   /* an order is pending again, so otadata points here again */
        say("installed %s, and a newer order arrived meanwhile: carrying that out", version);
        return;
    }
    chain_order_clear();
    char line[64];
    snprintf(line, sizeof(line), "ok %.32s", version);
    chain_last_set(line);
    say("installed %s: restarting into it", version);
    vTaskDelay(pdMS_TO_TICKS(1500));   /* lets the report leave over the broker first */
    esp_restart();
}

/* A failed attempt. After the third, an app that still validates is booted again and the order dropped:
 * a download that never reached the erase has cost nothing, and a dark panel is worse than an old one. */
static void failed(unsigned attempt, const char *why)
{
    char line[200];
    snprintf(line, sizeof(line), "failed %.180s", why);
    chain_last_set(line);
    char ignore[80];
    if (attempt >= 2 && app_bootable(ignore, sizeof(ignore))) {
        chain_order_clear();
        boot_app("three attempts failed and the app is intact");
    }
}

/* Orders until one installs: back-off retries, a new order replacing the old, never returning. */
static void serve(chain_order_t *order, bool have, bool online)
{
    char why[200] = "";
    static const int backoff_seconds[] = {5, 15, 45, 120, 300, 600};
    for (unsigned attempt = 0;; attempt++) {
        if (!have) {
            say("waiting for an order: CHAIN src=url url=https://... version=... board=... on dn/ctrl");
            have = link_wait_order(300) && chain_order_load(order, why, sizeof(why)) == ESP_OK;
            attempt = (unsigned) -1;   /* the next order is attempt 1 */
            continue;
        }
        if (!online) {
            online = network_up(60);
        }
        say("order %u: %s %s", attempt + 1, order->src == CHAIN_SRC_URL ? order->url : "broker topic", order->version);
        chain_order_t done = *order;
        if (carry_out(order, why, sizeof(why))) {
            finish(&done, order, why);
            attempt = (unsigned) -1;
            continue;
        }
        failed(attempt, why);
        int wait = backoff_seconds[attempt < 5 ? attempt : 5];
        say("attempt %u failed: %s - retrying in %d s", attempt + 1, why, wait);
        /* A new order replaces this one; otherwise the same one again after the back-off. */
        if (link_wait_order(wait)) {
            have = chain_order_load(order, why, sizeof(why)) == ESP_OK;
            attempt = (unsigned) -1;
        }
    }
}

void app_main(void)
{
    const esp_app_desc_t *me = esp_app_get_description();
    ESP_LOGW(TAG, "chain loader %s", me->version);
    /* Never erase NVS here: it holds the only copy of the Wi-Fi and broker credentials. */
    esp_err_t result = nvs_flash_init();
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "NVS unreadable (%s): no credentials, nothing to fetch with", esp_err_to_name(result));
    }
    esp_ota_mark_app_valid_cancel_rollback();
    if (!chain_layout(&s_loader, &s_app)) {
        ESP_LOGE(TAG, "this partition table has no `loader` and `app` slots");
        for (;;) {
            vTaskDelay(portMAX_DELAY);
        }
    }

    char why[200] = "";
    chain_order_t order;
    result = chain_order_load(&order, why, sizeof(why));
    bool have = result == ESP_OK;
    char state[120] = "";
    if (!have && app_bootable(state, sizeof(state))) {
        boot_app(result == ESP_ERR_NOT_FOUND ? "no order" : "no order this loader can read");
    }
    bool online = network_up(60);
    link_start();
    link_ready(20);
    if (result != ESP_OK && result != ESP_ERR_NOT_FOUND) {
        say("dropped an order that could not be read: %s", why);
    }
    if (!have && state[0]) {
        say("%s", state);
    }

    serve(&order, have, online);
}
