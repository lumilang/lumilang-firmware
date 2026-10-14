/* @req OTA-11
 * @req OTA-2
 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "psa/crypto.h"

#include "loader.h"

static struct {
    bool active;
    esp_ota_handle_t handle;
    const esp_partition_t *part;
    uint32_t size, written;
    psa_hash_operation_t sha;
} transfer;

bool sink_begin(const esp_partition_t *app, uint32_t size, char *why, size_t why_size)
{
    sink_abort();
    if (size == 0 || size > app->size) {
        snprintf(why, why_size, "the image is %u bytes and the app slot holds %u", (unsigned) size, (unsigned) app->size);
        return false;
    }
    /* A real length, never OTA_SIZE_UNKNOWN: esp_ota_begin bounds-checks it before it erases anything. */
    esp_err_t result = esp_ota_begin(app, size, &transfer.handle);
    if (result != ESP_OK) {
        snprintf(why, why_size, "esp_ota_begin: %s", esp_err_to_name(result));
        return false;
    }
    transfer.sha = psa_hash_operation_init();
    psa_hash_setup(&transfer.sha, PSA_ALG_SHA_256);
    transfer.active = true;
    transfer.part = app;
    transfer.size = size;
    transfer.written = 0;
    return true;
}

bool sink_write(const void *data, size_t length, char *why, size_t why_size)
{
    if (!transfer.active || transfer.written + length > transfer.size) {
        snprintf(why, why_size, "more bytes than the %u the order promised", (unsigned) transfer.size);
        sink_abort();
        return false;
    }
    esp_err_t result = esp_ota_write(transfer.handle, data, length);
    if (result != ESP_OK) {
        snprintf(why, why_size, "flash write at %u: %s", (unsigned) transfer.written, esp_err_to_name(result));
        sink_abort();
        return false;
    }
    psa_hash_update(&transfer.sha, data, length);
    transfer.written += (uint32_t) length;
    return true;
}

uint32_t sink_written(void)
{
    return transfer.written;
}

void sink_abort(void)
{
    if (transfer.active) {
        esp_ota_abort(transfer.handle);
        psa_hash_abort(&transfer.sha);
        transfer.active = false;
    }
}

bool sink_end(const chain_order_t *order, char *why, size_t why_size)
{
    if (!transfer.active) {
        snprintf(why, why_size, "no transfer open");
        return false;
    }
    if (transfer.written != transfer.size) {
        snprintf(why, why_size, "%u of %u bytes arrived", (unsigned) transfer.written, (unsigned) transfer.size);
        sink_abort();
        return false;
    }
    uint8_t got[32];
    size_t digest_length = 0;
    psa_hash_finish(&transfer.sha, got, sizeof(got), &digest_length);
    if (order->has_sha && memcmp(got, order->sha, 32)) {
        char hex[65];
        chain_hex(got, hex);
        snprintf(why, why_size, "sha256 %.16s... is not the one ordered", hex);
        esp_ota_abort(transfer.handle);
        transfer.active = false;
        return false;
    }
    transfer.active = false;
    /* Validates the image (chip id, segments, its own hash) and, in a signed build, the signature. */
    esp_err_t result = esp_ota_end(transfer.handle);
    if (result != ESP_OK) {
        snprintf(why, why_size, "%s", result == ESP_ERR_OTA_VALIDATE_FAILED
                 ? "the image failed validation: damaged, for another chip, or not signed by this fleet's key"
                 : esp_err_to_name(result));
        return false;
    }
    esp_app_desc_t description;
    if (esp_ota_get_partition_description(transfer.part, &description) != ESP_OK) {
        snprintf(why, why_size, "no app descriptor in the written image");
        return false;
    }
    if (!strncmp(description.project_name, CHAIN_LOADER_PROJECT, sizeof(description.project_name))) {
        snprintf(why, why_size, "that image is a loader, not an app");
        return false;
    }
    if (order->version[0] && strncmp(description.version, order->version, sizeof(description.version))) {
        snprintf(why, why_size, "the image says %.32s, the order said %s", description.version, order->version);
        return false;
    }
    result = esp_ota_set_boot_partition(transfer.part);
    if (result != ESP_OK) {
        snprintf(why, why_size, "esp_ota_set_boot_partition: %s", esp_err_to_name(result));
        return false;
    }
    snprintf(why, why_size, "%.32s", description.version);
    return true;
}
