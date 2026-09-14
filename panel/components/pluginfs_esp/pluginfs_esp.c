/* @req PLG-44 — see include/pluginfs_esp.h for what this is and what real
 * hardware behavior it was checked against. */
#include "pluginfs_esp.h"

#include "esp_partition.h"

static int esp_backend_erase(void *ctx, uint32_t block, uint32_t block_count) {
    const esp_partition_t *part = (const esp_partition_t *) ctx;
    esp_err_t err = esp_partition_erase_range(part, (size_t) block * PLUGINFS_BLOCK_SIZE,
                                               (size_t) block_count * PLUGINFS_BLOCK_SIZE);
    return (err == ESP_OK) ? 0 : -1;
}

static int esp_backend_write(void *ctx, uint32_t block, uint32_t byte_offset, const void *data, size_t len) {
    const esp_partition_t *part = (const esp_partition_t *) ctx;
    size_t offset = (size_t) block * PLUGINFS_BLOCK_SIZE + byte_offset;
    esp_err_t err = esp_partition_write(part, offset, data, len);
    return (err == ESP_OK) ? 0 : -1;
}

static int esp_backend_read(void *ctx, uint32_t block, uint32_t byte_offset, void *data, size_t len) {
    const esp_partition_t *part = (const esp_partition_t *) ctx;
    size_t offset = (size_t) block * PLUGINFS_BLOCK_SIZE + byte_offset;
    esp_err_t err = esp_partition_read(part, offset, data, len);
    return (err == ESP_OK) ? 0 : -1;
}

bool pluginfs_esp_backend(pluginfs_backend_t *out, uint32_t *total_blocks_out) {
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
    if (part == NULL) {
        return false;
    }
    if (part->size % PLUGINFS_BLOCK_SIZE != 0) {
        return false;
    }
    uint32_t blocks = (uint32_t) (part->size / PLUGINFS_BLOCK_SIZE);
    if (blocks > PLUGINFS_MAX_BLOCKS) {
        blocks = PLUGINFS_MAX_BLOCKS; /* pluginfs.h's compile-time bound; a no-op today, the storage partition is exactly this size */
    }
    out->ctx = (void *) part;
    out->erase = esp_backend_erase;
    out->write = esp_backend_write;
    out->read = esp_backend_read;
    if (total_blocks_out != NULL) {
        *total_blocks_out = blocks;
    }
    return true;
}

_Static_assert(sizeof(esp_partition_mmap_handle_t) == sizeof(uint32_t),
               "pluginfs_esp.h carries the mmap handle as a uint32_t");

const uint8_t *pluginfs_esp_map(const pluginfs_backend_t *dev, uint32_t start_block,
                                uint32_t length, uint32_t *handle) {
    const void *ptr = NULL;
    esp_partition_mmap_handle_t h;
    if (dev == NULL || dev->ctx == NULL || length == 0
        || esp_partition_mmap((const esp_partition_t *) dev->ctx,
                              (size_t) start_block * PLUGINFS_BLOCK_SIZE, length,
                              ESP_PARTITION_MMAP_DATA, &ptr, &h) != ESP_OK) {
        return NULL;
    }
    *handle = h;
    return (const uint8_t *) ptr;
}

void pluginfs_esp_unmap(uint32_t handle) {
    esp_partition_munmap((esp_partition_mmap_handle_t) handle);
}
