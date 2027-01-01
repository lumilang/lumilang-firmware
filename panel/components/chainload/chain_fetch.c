/* @req OTA-11
 * @req OTA-15
 * @req OTA-2
 *
 * The one write path into a chain table's slots, for the loader (the app slot) and the
 * app (the loader slot): partition calls only, so otadata is never written here.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chainload.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "psa/crypto.h"
#include "sdkconfig.h"
#include "../../main/store_url.h"   /* as in chainload.c */

struct chain_sink {
    const esp_partition_t *slot;
    uint32_t size, written;
    bool has_sha;
    uint8_t sha_ordered[32];
    char version[CHAIN_VER_MAX];
    psa_hash_operation_t sha;
    uint8_t head[CHAIN_HEAD_BYTES];
};

static bool on_probation(void)
{
    esp_ota_img_states_t state;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK
           && state == ESP_OTA_IMG_PENDING_VERIFY;
}

chain_sink_t *chain_sink_begin(const esp_partition_t *slot, uint32_t size, const chain_order_t *order,
                               char *why, size_t why_size)
{
    if (size < CHAIN_HEAD_BYTES || size > slot->size) {
        snprintf(why, why_size, "the image is %u bytes and the %s slot holds %u", (unsigned) size, slot->label,
                 (unsigned) slot->size);
        return NULL;
    }
    if (!chain_slot_writable(slot == esp_ota_get_running_partition(), on_probation(), why, why_size)) {
        return NULL;
    }
    chain_sink_t *sink = calloc(1, sizeof(*sink));
    if (!sink) {
        snprintf(why, why_size, "no memory for the transfer");
        return NULL;
    }
    sink->slot = slot;
    sink->size = size;
    sink->has_sha = order->has_sha;
    memcpy(sink->sha_ordered, order->sha, sizeof(sink->sha_ordered));
    memcpy(sink->version, order->version, sizeof(sink->version));
    sink->sha = psa_hash_operation_init();
    psa_hash_setup(&sink->sha, PSA_ALG_SHA_256);
    return sink;
}

/* The head is complete: judge it (an app also by its build number), then erase exactly what the image will cover. */
static bool open_slot(chain_sink_t *sink, char *why, size_t why_size)
{
    bool loader_slot = !strcmp(sink->slot->label, CHAIN_LOADER_LABEL);
    if (!chain_head_ok(sink->head, loader_slot, CONFIG_IDF_FIRMWARE_CHIP_ID, sink->version, why, why_size)) {
        return false;
    }
    if (!loader_slot) {
        esp_app_desc_t replaced;
        uint32_t running = esp_ota_get_partition_description(sink->slot, &replaced) == ESP_OK ? replaced.secure_version : 0;
        if (!chain_head_number_ok(sink->head, running, chain_kept_floor(), why, why_size)) {
            return false;
        }
    }
    uint32_t sector = sink->slot->erase_size;
    esp_err_t result = esp_partition_erase_range(sink->slot, 0, (sink->size + sector - 1) / sector * sector);
    if (result != ESP_OK) {
        snprintf(why, why_size, "erasing the %s slot: %s", sink->slot->label, esp_err_to_name(result));
        return false;
    }
    return true;
}

bool chain_sink_write(chain_sink_t *sink, const void *data, size_t length, char *why, size_t why_size)
{
    if (sink->written + length > sink->size) {
        snprintf(why, why_size, "more bytes than the %u the order promised", (unsigned) sink->size);
        return false;
    }
    psa_hash_update(&sink->sha, data, length);
    const uint8_t *bytes = data;
    if (sink->written < CHAIN_HEAD_BYTES) {
        size_t take = CHAIN_HEAD_BYTES - sink->written < length ? CHAIN_HEAD_BYTES - sink->written : length;
        memcpy(sink->head + sink->written, bytes, take);
        sink->written += (uint32_t) take;
        bytes += take;
        length -= take;
        if (sink->written == CHAIN_HEAD_BYTES && !open_slot(sink, why, why_size)) {
            return false;
        }
    }
    if (length) {
        esp_err_t result = esp_partition_write(sink->slot, sink->written, bytes, length);
        if (result != ESP_OK) {
            snprintf(why, why_size, "flash write at %u: %s", (unsigned) sink->written, esp_err_to_name(result));
            return false;
        }
        sink->written += (uint32_t) length;
    }
    return true;
}

uint32_t chain_sink_written(const chain_sink_t *sink)
{
    return sink->written;
}

void chain_sink_abort(chain_sink_t *sink)
{
    if (sink) {
        psa_hash_abort(&sink->sha);
        free(sink);
    }
}

/* Head first, then the whole image as the bootloader will read it. False leaves the slot with no image. */
static bool commit(chain_sink_t *sink, char *why, size_t why_size)
{
    esp_err_t result = esp_partition_write(sink->slot, 0, sink->head, CHAIN_HEAD_BYTES);
    const esp_partition_pos_t position = {.offset = sink->slot->address, .size = sink->slot->size};
    esp_image_metadata_t metadata;
    if (result == ESP_OK && esp_image_verify(ESP_IMAGE_VERIFY, &position, &metadata) == ESP_OK) {
        return true;
    }
    esp_partition_erase_range(sink->slot, 0, sink->slot->erase_size);
    if (result != ESP_OK) {
        snprintf(why, why_size, "flash write of the image head: %s", esp_err_to_name(result));
    } else {
        snprintf(why, why_size, "the image failed validation: damaged, for another chip, or not signed by this fleet's key");
    }
    return false;
}

bool chain_sink_end(chain_sink_t *sink, char *why, size_t why_size)
{
    bool ok = false;
    uint8_t got[32];
    size_t digest_length = 0;
    if (sink->written != sink->size) {
        snprintf(why, why_size, "%u of %u bytes arrived", (unsigned) sink->written, (unsigned) sink->size);
    } else if (psa_hash_finish(&sink->sha, got, sizeof(got), &digest_length) != PSA_SUCCESS) {
        snprintf(why, why_size, "the sha256 could not be finished");
    } else if (sink->has_sha && memcmp(got, sink->sha_ordered, sizeof(got))) {
        char hex[65];
        chain_hex(got, hex);
        snprintf(why, why_size, "sha256 %.16s... is not the one ordered", hex);
    } else if (commit(sink, why, why_size)) {
        snprintf(why, why_size, "%s", sink->version);   /* chain_head_ok() held the image to it */
        ok = true;
    }
    chain_sink_abort(sink);
    return ok;
}

/* The body into the sink, progress at each 10 %. */
static bool stream(esp_http_client_handle_t client, chain_sink_t *sink, uint32_t size,
                   void (*progress)(uint32_t, uint32_t), char *why, size_t why_size)
{
    enum { BLOCK = 4096 };
    char *block = malloc(BLOCK);
    if (!block) {
        snprintf(why, why_size, "no memory for a download block");
        return false;
    }
    bool ok = true;
    int last_tenth = -1;
    while (ok && chain_sink_written(sink) < size) {
        int received = esp_http_client_read(client, block, BLOCK);
        if (received <= 0) {
            snprintf(why, why_size, "the download stopped at %u of %u bytes", (unsigned) chain_sink_written(sink),
                     (unsigned) size);
            ok = false;
        } else {
            ok = chain_sink_write(sink, block, (size_t) received, why, why_size);
        }
        int tenth = (int) ((uint64_t) chain_sink_written(sink) * 10 / size);
        if (ok && progress && tenth != last_tenth) {
            last_tenth = tenth;
            progress(chain_sink_written(sink), size);
        }
    }
    free(block);
    return ok;
}

/* The size to bound the erase by: the order's, else Content-Length; 0 with `why` on a mismatch or neither. */
static uint32_t bounded_size(const chain_order_t *order, int64_t content_length, char *why, size_t why_size)
{
    if (order->size && content_length > 0 && content_length != (int64_t) order->size) {
        snprintf(why, why_size, "the server offers %lld bytes, the order said %u", (long long) content_length,
                 (unsigned) order->size);
        return 0;
    }
    uint32_t size = order->size ? order->size : (uint32_t) (content_length > 0 ? content_length : 0);
    if (!size) {
        snprintf(why, why_size, "no Content-Length and no size in the order: nothing bounds the write before the erase");
    }
    return size;
}

/* panel/main/tls_dates.c, where the image has it: the bundle's attach with no date judged (the order's image is signed). The loader
 * carries no clock and no such file, and its attach is the stock one. @req SEC-65 */
__attribute__((weak)) esp_err_t tls_dates_undated(void *config);

static esp_err_t attach_bundle(void *config)
{
    return tls_dates_undated ? tls_dates_undated(config) : esp_crt_bundle_attach(config);
}

static __attribute__((noinline)) void say_unreachable(const char *url, esp_err_t result, char *why, size_t why_size)   /* its buffer is off the stack before TLS */
{
    char shown[STORE_URL_SHOWN];
    snprintf(why, why_size, "could not reach <Redact>%s</Redact> (%s)", store_url_shown(url, shown), esp_err_to_name(result));
}

bool chain_fetch_url(const esp_partition_t *slot, const chain_order_t *order,
                     void (*progress)(uint32_t done, uint32_t total), char *why, size_t why_size)
{
    esp_http_client_config_t client_config = {
        .url = order->url,
        .crt_bundle_attach = attach_bundle,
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
        say_unreachable(order->url, result, why, why_size);
    } else {
        int64_t content_length = esp_http_client_fetch_headers(client);
        int status = esp_http_client_get_status_code(client);
        uint32_t size = 0;
        chain_sink_t *sink = NULL;
        if (status != 200) {
            snprintf(why, why_size, "the server answered %d", status);
        } else if ((size = bounded_size(order, content_length, why, why_size))
                   && (sink = chain_sink_begin(slot, size, order, why, why_size))) {
            if (stream(client, sink, size, progress, why, why_size)) {
                ok = chain_sink_end(sink, why, why_size);
            } else {
                chain_sink_abort(sink);
            }
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ok;
}
