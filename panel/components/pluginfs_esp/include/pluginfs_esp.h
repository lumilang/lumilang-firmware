#pragma once
/* @req PLG-44
 *
 * The real esp_partition_* backend for PluginFS's pluginfs_backend_t seam
 * (panel/components/pluginfs/include/pluginfs.h). Targets the `storage`
 * partition (panel/partitions.csv: data/spiffs, 0x620000, 0x100000 - 1 MiB,
 * currently unmounted elsewhere in panel/). PLUGINFS_MAX_BLOCKS (256,
 * pluginfs.h) is exactly this partition's size at PLUGINFS_BLOCK_SIZE
 * (4096) each, so the whole partition is used with no truncation.
 *
 * The one hazard worth stating here, not only in the research doc:
 * esp_partition_write() does NOT itself enforce erase-before-write the way
 * the host mock (panel/test/pluginfs_mock.c) does - on real NOR flash,
 * writing to a not-fully-erased region silently ANDs new bits into
 * existing ones instead of failing. pluginfs.c's own erase-before-write
 * discipline (audited call by call) is the only thing standing between
 * this backend and silent corruption. Everything else checked here
 * against the pinned IDF - erase timing, out-of-bounds handling - is in
 * ~/research/pluginfs-esp-partition-backend.md, not restated here. */
#include <stdbool.h>
#include <stdint.h>

#include "pluginfs.h"

/* Finds the `storage` partition and fills *out with a backend bound to it.
 * *total_blocks_out receives the partition's size in PLUGINFS_BLOCK_SIZE
 * blocks (capped at PLUGINFS_MAX_BLOCKS, pluginfs.h's compile-time bound -
 * a no-op cap today, since the partition is exactly that size). Returns
 * false, touching neither *out nor *total_blocks_out, if the partition
 * table has no such entry or its size is not a whole number of blocks -
 * both a build-time fact (partitions.csv), not something a caller can fix
 * at runtime, so this is a refusal to mount, not a retryable error. */
bool pluginfs_esp_backend(pluginfs_backend_t *out, uint32_t *total_blocks_out);

/* Maps `length` bytes starting at `start_block` of the partition `dev` is
 * bound to, read-only, so a module runs straight off flash with no copy in
 * RAM - the contiguity PluginFS exists for. NULL on failure. Valid until
 * pluginfs_esp_unmap(*handle); the blocks must not be erased or rewritten
 * meanwhile (pluginfs.h, precondition 2). @req PLG-49 */
const uint8_t *pluginfs_esp_map(const pluginfs_backend_t *dev, uint32_t start_block,
                                uint32_t length, uint32_t *handle);
void pluginfs_esp_unmap(uint32_t handle);
