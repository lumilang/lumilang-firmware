/* @req PLG-1
 * @req PLG-5
 * @req OTA-3
 *
 *
 * Following a set from the store is one NVS string panel_ota.c reads; nothing here downloads, or there would be two install paths.
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "panel.h"
#include "store_url.h"

static const char *TAG = "store";

/* The same namespace and key panel_ota.c reads. One place decides where the
 * manifest is; this one writes it and that one reads it, and there is no
 * second copy to disagree. */
#define NS   "ota"
#define KEY  "url"

/* The store's location, as a function rather than a macro reaching across a
 * component boundary. One copy of the string, in store_url.h, which is what
 * tools/test_store.py checks against tools/mkstore.py. */
const char *panel_store_origin(void)
{
    return PANEL_STORE_ORIGIN;
}

void panel_store_channel(char *out, size_t n)
{
    panel_ota_manifest_url(out, n);
}

bool panel_store_following_store(void)
{
    char url[256];
    panel_store_channel(url, sizeof(url));
    return strncmp(url, PANEL_STORE_ORIGIN, strlen(PANEL_STORE_ORIGIN)) == 0;
}

bool panel_store_set(char *out, size_t n)
{
    return store_url_set_id(panel_ota_running_version(), out, n);
}

esp_err_t panel_store_follow(const char *url, char *why, size_t whyn)
{
    if (!store_url_ok(url, why, whyn)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (panel_ota_source() != UPDATE_SOURCE_SITE) {   /* @req OTA-3: no pass would install it */
        snprintf(why, whyn, "Settings has updates from: %s. Choose lumilang.ai first.", panel_ota_source_name());
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        snprintf(why, whyn, "could not open the store: %s",
                 esp_err_to_name(err));
        return err;
    }
    err = nvs_set_str(h, KEY, url);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        snprintf(why, whyn, "could not save it: %s", esp_err_to_name(err));
        return err;
    }
    /* Not fetching here: the watch's own pass checks now, so there is one install path. */
    ESP_LOGI(TAG, "now following <Redact>%s</Redact> - the next check installs whatever it "
                  "names", url);
    panel_ota_channel_changed();
    return ESP_OK;
}

esp_err_t panel_store_unfollow(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_erase_key(h, KEY);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;       /* already on the compiled-in channel */
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err == ESP_OK) {
        panel_ota_channel_changed();
    }
    return err;
}
