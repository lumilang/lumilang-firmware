/* @req PLG-1
 * @req PLG-5
 * @req OTA-3
 * @req BIZ-11
 *
 * Following a set from the store.
 *
 * This is the entire device-side of "install a plugin", and it is four lines
 * of NVS. That is not an accident and it is the argument for the whole design:
 * a plugin set is composed into an image (PLG-1), the image is announced by a
 * manifest, the panel already fetches a manifest once a minute and installs
 * anything newer (OTA-3), and the set identifier already travels in the
 * version string (PLG-5). So the only thing missing was choosing *which*
 * manifest - and that is a string in the store panel_ota.c already reads.
 *
 * Nothing here downloads, verifies, writes flash or reboots. If it did, this
 * would be a second update path, and OTA-2's signing and probation and OTA-4's
 * recoverability would have to be built again beside it, worse. A store that
 * needs a new way to reach a device has misunderstood the device.
 *
 * BIZ-11 falls out of the same shape: a take-down is a set composed without
 * the plugin, published to the channel this panel is already following. The
 * panel does not need to be told a plugin was withdrawn; it takes the next
 * image the way it takes any other.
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
    /* Deliberately not restarting and deliberately not fetching. The watch
     * task checks within the minute and installs what it finds, which is the
     * behaviour a panel on a wall already has; a special path that installed
     * immediately would be a second one to get right. */
    ESP_LOGI(TAG, "now following %s - the next check installs whatever it "
                  "names", url);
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
    return err;
}
