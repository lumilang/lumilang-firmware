/* See pluginfs_mock.h. */
#include "pluginfs_mock.h"

#include <stdlib.h>
#include <string.h>

/* Counts one erase or write: 0 to do it, 1 to do its first half and fail, -1 to fail. */
static int fault(pluginfs_mock_t *m) {
    m->op_count++;
    if (m->fail_after <= 0 || m->op_count < (uint32_t)m->fail_after) {
        return 0;
    }
    return m->tear && m->op_count == (uint32_t)m->fail_after ? 1 : -1;
}

static int mock_erase(void *ctx, uint32_t block, uint32_t count) {
    pluginfs_mock_t *m = (pluginfs_mock_t *)ctx;
    int failed = fault(m);
    if (failed > 0) {
        memset(m->storage + (size_t)block * PLUGINFS_BLOCK_SIZE, 0xFF, PLUGINFS_BLOCK_SIZE / 2);
        m->erased[block] = false;
    }
    if (failed || (uint64_t)block + count > m->total_blocks) {
        return -1;
    }
    memset(m->storage + (size_t)block * PLUGINFS_BLOCK_SIZE, 0xFF, (size_t)count * PLUGINFS_BLOCK_SIZE);
    for (uint32_t b = block; b < block + count; b++) {
        m->erased[b] = true;
    }
    return 0;
}

/* As NOR flash does: a write only clears bits, so bytes written twice without an erase come out wrong. */
static void program(uint8_t *at, const void *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        at[i] &= ((const uint8_t *)data)[i];
    }
}

static int mock_write(void *ctx, uint32_t block, uint32_t byte_offset, const void *data, size_t len) {
    pluginfs_mock_t *m = (pluginfs_mock_t *)ctx;
    int failed = fault(m);
    if (failed > 0) {
        program(m->storage + (size_t)block * PLUGINFS_BLOCK_SIZE + byte_offset, data, (len + 1) / 2);
    }
    if (failed) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    size_t abs_start = (size_t)block * PLUGINFS_BLOCK_SIZE + byte_offset;
    size_t abs_end = abs_start + len; /* exclusive */
    if (abs_end > (size_t)m->total_blocks * PLUGINFS_BLOCK_SIZE) {
        return -1;
    }
    uint32_t first_block = (uint32_t)(abs_start / PLUGINFS_BLOCK_SIZE);
    uint32_t last_block = (uint32_t)((abs_end - 1) / PLUGINFS_BLOCK_SIZE);
    /* Every block this write touches must have been erase()'d - matches
     * NOR flash's own rule and catches a real bug class: a write that
     * skips the erase step it should have taken. */
    for (uint32_t b = first_block; b <= last_block; b++) {
        if (!m->erased[b]) {
            return -1;
        }
    }
    program(m->storage + abs_start, data, len);
    if (byte_offset == 0 && first_block < PLUGINFS_TABLE_PAGES) {
        m->table_header_writes++; /* one per table_commit() - see pluginfs_mock.h */
    }
    return 0;
}

static int mock_read(void *ctx, uint32_t block, uint32_t byte_offset, void *data, size_t len) {
    pluginfs_mock_t *m = (pluginfs_mock_t *)ctx;
    if (len == 0) {
        return 0;
    }
    size_t abs_start = (size_t)block * PLUGINFS_BLOCK_SIZE + byte_offset;
    size_t abs_end = abs_start + len;
    if (abs_end > (size_t)m->total_blocks * PLUGINFS_BLOCK_SIZE) {
        return -1;
    }
    memcpy(data, m->storage + abs_start, len);
    return 0; /* reads always succeed - a "dead device" fault only affects mutating calls, matching the sweep this file exists for */
}

void pluginfs_mock_init(pluginfs_mock_t *m, uint32_t total_blocks) {
    memset(m, 0, sizeof(*m));
    m->total_blocks = total_blocks;
    m->storage = malloc((size_t)total_blocks * PLUGINFS_BLOCK_SIZE);
    m->erased = calloc(total_blocks, sizeof(bool));
    pluginfs_mock_reset(m);
}

void pluginfs_mock_free(pluginfs_mock_t *m) {
    free(m->storage);
    free(m->erased);
    m->storage = NULL;
    m->erased = NULL;
}

void pluginfs_mock_reset(pluginfs_mock_t *m) {
    memset(m->storage, 0xFF, (size_t)m->total_blocks * PLUGINFS_BLOCK_SIZE);
    for (uint32_t i = 0; i < m->total_blocks; i++) {
        m->erased[i] = true; /* a fresh device reads as erased */
    }
    m->op_count = 0;
    m->fail_after = -1;
    m->tear = false;
    m->table_header_writes = 0;
}

pluginfs_backend_t pluginfs_mock_backend(pluginfs_mock_t *m) {
    m->backend.ctx = m;
    m->backend.erase = mock_erase;
    m->backend.write = mock_write;
    m->backend.read = mock_read;
    return m->backend;
}

/* A small, deterministic, streaming (chunk-boundary-invariant) rolling
 * hash - not SHA-256, just enough to prove pluginfs.c's own digest-shaped
 * logic (dirty-flag verify, defrag copy confirmation, trusted-clear-on-
 * mismatch, ...) without a crypto dependency in a host-only test. State
 * layout inside the opaque PLUGINFS_DIGEST_STATE_LEN buffer: 8 uint32
 * lanes (32 bytes, the output), then a uint64 running byte position (so
 * the same content hashes identically however it is chunked across
 * update() calls - required for panel/test/test_pluginfs.c's chunk-size
 * independence check). */
static void mock_digest_init(uint8_t state[PLUGINFS_DIGEST_STATE_LEN]) {
    static const uint32_t iv[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    memset(state, 0, PLUGINFS_DIGEST_STATE_LEN);
    memcpy(state, iv, sizeof(iv));
}

static void mock_digest_update(uint8_t state[PLUGINFS_DIGEST_STATE_LEN], const void *data, size_t len) {
    uint32_t lanes[8];
    uint64_t pos;
    memcpy(lanes, state, sizeof(lanes));
    memcpy(&pos, state + sizeof(lanes), sizeof(pos));
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        uint32_t lane = (uint32_t)((pos + i) % 8u);
        lanes[lane] ^= p[i];
        lanes[lane] *= 16777619u; /* FNV prime, borrowed as a mixing constant */
        lanes[lane] = (lanes[lane] << 7) | (lanes[lane] >> 25);
    }
    pos += len;
    memcpy(state, lanes, sizeof(lanes));
    memcpy(state + sizeof(lanes), &pos, sizeof(pos));
}

static bool mock_digest_final(uint8_t state[PLUGINFS_DIGEST_STATE_LEN], uint8_t out[PLUGINFS_SHA256_LEN]) {
    memcpy(out, state, PLUGINFS_SHA256_LEN);
    return true;
}

const pluginfs_digest_ops_t pluginfs_mock_digest = {
    .init = mock_digest_init,
    .update = mock_digest_update,
    .final = mock_digest_final,
};
