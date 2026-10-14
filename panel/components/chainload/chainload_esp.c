/* @req OTA-11 */
#include "chainload.h"

#include <stdio.h>
#include <string.h>

#include "esp_ota_ops.h"
#include "nvs.h"

bool chain_layout(const esp_partition_t **loader, const esp_partition_t **app)
{
    const esp_partition_t *l = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                   ESP_PARTITION_SUBTYPE_ANY, CHAIN_LOADER_LABEL);
    const esp_partition_t *a = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                   ESP_PARTITION_SUBTYPE_ANY, CHAIN_APP_LABEL);
    if (loader) {
        *loader = l;
    }
    if (app) {
        *app = a;
    }
    return l && a;
}

static esp_err_t put(const char *key, const char *val)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(CHAIN_NS, NVS_READWRITE, &h);
    if (e != ESP_OK) {
        return e;
    }
    e = val ? nvs_set_str(h, key, val) : nvs_erase_key(h, key);
    if (!val && e == ESP_ERR_NVS_NOT_FOUND) {
        e = ESP_OK;
    }
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e;
}

static esp_err_t get(const char *key, char *out, size_t n)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(CHAIN_NS, NVS_READONLY, &h);
    if (e != ESP_OK) {
        return e == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : e;
    }
    size_t len = n;
    e = nvs_get_str(h, key, out, &len);
    nvs_close(h);
    return e == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : e;
}

esp_err_t chain_order_store(const chain_order_t *o)
{
    char text[CHAIN_TEXT_MAX];
    if (!chain_order_format(o, text, sizeof(text))) {
        return ESP_ERR_INVALID_SIZE;
    }
    return put(CHAIN_KEY_ORDER, text);
}

esp_err_t chain_order_load(chain_order_t *o, char *why, size_t whyn)
{
    char text[CHAIN_TEXT_MAX];
    esp_err_t e = get(CHAIN_KEY_ORDER, text, sizeof(text));
    if (e != ESP_OK) {
        if (e != ESP_ERR_NOT_FOUND) {
            snprintf(why, whyn, "the order could not be read (%s)", esp_err_to_name(e));
        }
        return e;
    }
    if (!chain_order_parse(text, o, why, whyn)) {
        put(CHAIN_KEY_ORDER, NULL);   /* an order nobody can carry out would loop the loader forever */
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t chain_order_clear(void)
{
    return put(CHAIN_KEY_ORDER, NULL);
}

bool chain_push_ok(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("ota", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "push_ok", &v);
        nvs_close(h);
    }
    return v == 1;
}

esp_err_t chain_last_set(const char *line)
{
    return put(CHAIN_KEY_LAST, line);
}

bool chain_last_take(char *out, size_t n)
{
    if (get(CHAIN_KEY_LAST, out, n) != ESP_OK) {
        return false;
    }
    put(CHAIN_KEY_LAST, NULL);
    return true;
}

esp_err_t chain_handover(const chain_order_t *o, char *why, size_t whyn)
{
    const esp_partition_t *loader, *app;
    if (!chain_layout(&loader, &app)) {
        snprintf(why, whyn, "this board has no loader slot: its partition table is not a chain-load table");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (o->size > app->size) {
        snprintf(why, whyn, "the image is %u bytes and the app slot holds %u",
                 (unsigned) o->size, (unsigned) app->size);
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t e = chain_order_store(o);
    if (e != ESP_OK) {
        snprintf(why, whyn, "the order could not be stored (%s)", esp_err_to_name(e));
        return e;
    }
    /* esp_ota_set_boot_partition() validates the loader image first, so an empty or damaged loader slot refuses here, not after a reboot. */
    e = esp_ota_set_boot_partition(loader);
    if (e != ESP_OK) {
        chain_order_clear();
        snprintf(why, whyn, "the loader slot holds no bootable loader (%s)", esp_err_to_name(e));
        return e;
    }
    return ESP_OK;
}
