/* @req PLG-43
 *
 * PluginFS asked directly: does the allocator keep every guarantee
 * panel/components/pluginfs/include/pluginfs.h claims, against a host-memory
 * mock block device (panel/test/pluginfs_mock.c/.h) standing in for real
 * flash?
 *
 *     python3 panel/test/test_pluginfs.py       (finds cc, builds, runs)
 *
 * The oracle throughout is pluginfs.h's own documented contract, checked two
 * ways:
 *
 *   - **Behavioural** checks call the public API and inspect what came back
 *     - an entry's start_block/block_count, pluginfs_find()/_verify(), the
 *     mock's own storage bytes.
 *   - **Torn-write** checks are the largest category and the reason this
 *     suite exists rather than a smaller hand-picked spot check: the mock
 *     backend (pluginfs_mock.h) can be told to go "dead" - every erase/write
 *     call from the Nth one onward fails and touches nothing, simulating a
 *     power loss - and each sweep here replays one whole operation (an
 *     install, an update, a defrag pass, a multi-chunk streaming session)
 *     once per N across the full range of flash-mutating calls that
 *     operation makes, remounting fresh after every single one and checking
 *     one invariant: a mount always succeeds, and every entry pluginfs_find()
 *     reports also passes pluginfs_verify() - never an entry that looks
 *     occupied but whose bytes don't check out, and never data lost that was
 *     already durable before the crashed operation began. This is
 *     necessarily systematic (a loop over every N) rather than a few
 *     hand-picked crash points, because the whole claim under test is "no
 *     matter where power is lost, the next mount always recovers to a valid
 *     state" - a claim a handful of chosen points cannot actually establish.
 *
 * A hand-crafted table page (write_raw_table_page(), with its own
 * independent CRC32 - deliberately not sharing code with pluginfs.c's, so a
 * bug in one is not hidden by the same bug in the other) is how the mount-
 * time sanity-check tests get a CRC-valid but internally-inconsistent table
 * onto the mock device - something no sequence of public API calls can
 * produce on its own, by design.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pluginfs.h"
#include "pluginfs_mock.h"

static int g_checks = 0;
static int g_failures = 0;
static int g_torn_write_checks = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        g_checks++;                                                                 \
        if (!(cond)) {                                                              \
            g_failures++;                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                            \
    } while (0)

#define CHECK_EQ(a, b)                                                              \
    do {                                                                            \
        long _a = (long)(a), _b = (long)(b);                                        \
        g_checks++;                                                                 \
        if (_a != _b) {                                                             \
            g_failures++;                                                          \
            fprintf(stderr, "FAIL %s:%d: %s (%ld) != %s (%ld)\n", __FILE__, __LINE__, #a, _a, #b, _b); \
        }                                                                            \
    } while (0)

/* ---- test fixtures ---- */

#define TEST_TOTAL_BLOCKS 20u /* data_block_count = 18; reserve_pct 25 -> reserve 4, usable 14 */

/* m->backend (not a local pluginfs_backend_t) is what fs ends up pointing at
 * - see pluginfs_mock.h's own note on this. fresh() is a different function
 * from every one of its callers, so a local backend here would be a
 * dangling pointer the moment this function returns, while `fs` (handed
 * back by pointer) is still very much in use. */
static void fresh(pluginfs_mock_t *m, pluginfs_t *fs, uint32_t total_blocks, uint32_t reserve_pct) {
    pluginfs_mock_init(m, total_blocks);
    pluginfs_mock_backend(m);
    CHECK_EQ(pluginfs_format(&m->backend, total_blocks), PLUGINFS_OK);
    CHECK_EQ(pluginfs_mount(fs, &m->backend, total_blocks, reserve_pct, &pluginfs_mock_digest), PLUGINFS_OK);
}

static void fill_pattern(uint8_t *buf, uint32_t len, uint8_t seed) {
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(seed + i * 3 + (i >> 5));
    }
}

/* One-shot install/update: begin, one chunk, end. Returns whichever call's
 * error came first (PLUGINFS_OK only if all three succeeded). */
static pluginfs_err_t write_whole(pluginfs_t *fs, const char *id, const char *filename,
                                   const void *data, uint32_t len, const char *version,
                                   const uint8_t expected[PLUGINFS_SHA256_LEN]) {
    pluginfs_write_handle_t *h = NULL;
    pluginfs_err_t err = pluginfs_write_begin(fs, id, filename, len, version, expected, NULL, NULL, &h);
    if (err != PLUGINFS_OK) {
        return err;
    }
    err = pluginfs_write_chunk(fs, h, data, len);
    if (err != PLUGINFS_OK) {
        pluginfs_write_abort(fs, h);
        return err;
    }
    return pluginfs_write_end(fs, h);
}

/* Builds the fragmentation shape three tests need (@req PLG-47's set/halt-
 * entry-hook tests, all against TEST_TOTAL_BLOCKS/PLUGINFS_RESERVE_PCT_DEFAULT):
 * a[2,4) b[4,6) c[6,8) d[8,10) fl[10,16), then removes b and d, leaving two
 * separate 2-block gaps - the same shape
 * test_defrag_triggers_on_fragmentation() already proves triggers a defrag
 * for a 3-block request that neither gap alone can satisfy. */
static void build_abcd_fl_fragmented(pluginfs_mock_t *m, pluginfs_t *fs) {
    fresh(m, fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t b2[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(b2, sizeof(b2), 60);
    uint8_t filler[PLUGINFS_BLOCK_SIZE * 6];
    fill_pattern(filler, sizeof(filler), 61);
    CHECK_EQ(write_whole(fs, "a", "a.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(write_whole(fs, "b", "b.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(write_whole(fs, "c", "c.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(write_whole(fs, "d", "d.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(write_whole(fs, "fl", "fl.bin", filler, sizeof(filler), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(pluginfs_remove(fs, "b"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_remove(fs, "d"), PLUGINFS_OK);
}

/* ---- an independent CRC32 (same standard polynomial), used only to
 * hand-craft table pages - deliberately not shared code with pluginfs.c's
 * own crc32_compute(). ---- */
static uint32_t test_crc32(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

struct test_table_header {
    uint32_t magic;
    uint32_t seq;
    uint32_t entry_count;
    uint32_t crc32;
};

/* Writes a CRC-valid, mount-loadable table page directly to a mock device,
 * bypassing pluginfs.c entirely - the only way to get an internally-
 * inconsistent-but-CRC-valid table onto a device for the sanity-check tests. */
static void write_raw_table_page(pluginfs_mock_t *m, uint32_t page, uint32_t seq,
                                  const struct plugstore_entry *entries, uint32_t count) {
    /* Bypass the "must erase first" rule too, directly through storage. */
    memset(m->storage + (size_t)page * PLUGINFS_BLOCK_SIZE, 0xFF, PLUGINFS_BLOCK_SIZE);
    m->erased[page] = true;
    size_t entries_len = (size_t)count * sizeof(struct plugstore_entry);
    memcpy(m->storage + (size_t)page * PLUGINFS_BLOCK_SIZE + sizeof(struct test_table_header), entries, entries_len);
    struct test_table_header hdr = { PLUGINFS_TABLE_MAGIC, seq, count, test_crc32(entries, entries_len) };
    memcpy(m->storage + (size_t)page * PLUGINFS_BLOCK_SIZE, &hdr, sizeof(hdr));
}

static struct plugstore_entry make_entry(const char *id, uint16_t start_block, uint16_t block_count, uint32_t length, uint8_t flags) {
    struct plugstore_entry e;
    memset(&e, 0, sizeof(e));
    strncpy(e.plugin_id, id, PLUGINFS_PLUGIN_ID_LEN - 1);
    strncpy(e.filename, "f.bin", PLUGINFS_FILENAME_LEN - 1);
    e.length = length;
    e.start_block = start_block;
    e.block_count = block_count;
    e.flags = flags;
    return e;
}

/* ================= behavioural tests ================= */

static void test_install_contiguous_and_findable(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[9000];
    fill_pattern(data, sizeof(data), 1);
    CHECK_EQ(write_whole(&fs, "calc", "calc.wasm", data, sizeof(data), "1.0", NULL), PLUGINFS_OK);
    const struct plugstore_entry *e = pluginfs_find(&fs, "calc");
    CHECK(e != NULL);
    if (e) {
        CHECK_EQ(e->block_count, (sizeof(data) + PLUGINFS_BLOCK_SIZE - 1) / PLUGINFS_BLOCK_SIZE);
        CHECK_EQ(e->dirty, 0);
        CHECK(e->flags & PLUGINFS_FLAG_OCCUPIED);
        CHECK_EQ(e->length, sizeof(data));
        /* every block in [start_block, start_block+block_count) is occupied - contiguous, not split */
        for (uint32_t b = e->start_block; b < (uint32_t)e->start_block + e->block_count; b++) {
            CHECK(fs.occ[b]);
        }
    }
    uint8_t readback[9000];
    CHECK_EQ(pluginfs_read(&fs, "calc", readback, sizeof(readback)), PLUGINFS_OK);
    CHECK_EQ(memcmp(data, readback, sizeof(data)), 0);
    CHECK_EQ(pluginfs_verify(&fs, "calc"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_reject_genuinely_full_even_after_defrag(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT); /* usable = 14 blocks */
    uint8_t data[PLUGINFS_BLOCK_SIZE * 6];
    fill_pattern(data, sizeof(data), 2);
    CHECK_EQ(write_whole(&fs, "a", "a.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK); /* 6 blocks */
    CHECK_EQ(write_whole(&fs, "b", "b.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK); /* 6 blocks, 12 total */
    /* 2 blocks left in the usable region; ask for 4 - genuinely too big even
     * fully compacted (nothing is fragmented here at all). */
    uint8_t big[PLUGINFS_BLOCK_SIZE * 4];
    fill_pattern(big, sizeof(big), 3);
    uint32_t writes_before = m.table_header_writes;
    CHECK_EQ(write_whole(&fs, "c", "c.bin", big, sizeof(big), "1", NULL), PLUGINFS_ERR_NOSPACE);
    /* no defrag should even have been attempted - no extra table commit */
    CHECK_EQ(m.table_header_writes, writes_before);
    pluginfs_mock_free(&m);
}

static void test_reserve_not_used_by_normal_install_but_usable_by_defrag(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT); /* usable 14, reserve 4 */
    uint8_t data[PLUGINFS_BLOCK_SIZE * 14];
    fill_pattern(data, sizeof(data), 4);
    CHECK_EQ(write_whole(&fs, "a", "a.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK); /* fills the whole usable region */
    CHECK_EQ(pluginfs_free_blocks(&fs), 0u);
    /* One more byte cannot fit - reserve is never handed to a normal install. */
    uint8_t one[1] = { 9 };
    CHECK_EQ(write_whole(&fs, "b", "b.bin", one, 1, "1", NULL), PLUGINFS_ERR_NOSPACE);
    pluginfs_mock_free(&m);
}

static void test_defrag_not_triggered_when_first_fit_already_works(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT); /* usable 14, absolute blocks [2,16) */
    uint8_t b3[PLUGINFS_BLOCK_SIZE * 3];
    fill_pattern(b3, sizeof(b3), 5);
    CHECK_EQ(write_whole(&fs, "a", "a.bin", b3, sizeof(b3), "1", NULL), PLUGINFS_OK); /* [2,5) */
    CHECK_EQ(write_whole(&fs, "b", "b.bin", b3, sizeof(b3), "1", NULL), PLUGINFS_OK); /* [5,8) */
    CHECK_EQ(write_whole(&fs, "c", "c.bin", b3, sizeof(b3), "1", NULL), PLUGINFS_OK); /* [8,11) */
    CHECK_EQ(pluginfs_remove(&fs, "b"), PLUGINFS_OK); /* frees [5,8): a 3-block gap, big enough on its own */

    uint32_t writes_before = m.table_header_writes;
    uint8_t small[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(small, sizeof(small), 6);
    CHECK_EQ(write_whole(&fs, "d", "d.bin", small, sizeof(small), "1", NULL), PLUGINFS_OK); /* fits the gap directly */
    CHECK_EQ(m.table_header_writes, writes_before + 2); /* commit1 + commit2 only - no defrag attempted */
    pluginfs_mock_free(&m);
}

static void test_defrag_triggers_on_fragmentation(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT); /* usable 14, absolute blocks [2,16) */
    uint8_t b2[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(b2, sizeof(b2), 5);
    uint8_t filler[PLUGINFS_BLOCK_SIZE * 6];
    fill_pattern(filler, sizeof(filler), 6);
    CHECK_EQ(write_whole(&fs, "a", "a.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);      /* [2,4) */
    CHECK_EQ(write_whole(&fs, "b", "b.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);      /* [4,6) - removed below */
    CHECK_EQ(write_whole(&fs, "c", "c.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);      /* [6,8) */
    CHECK_EQ(write_whole(&fs, "d", "d.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);      /* [8,10) - removed below */
    CHECK_EQ(write_whole(&fs, "fl", "fl.bin", filler, sizeof(filler), "1", NULL), PLUGINFS_OK); /* [10,16) - fills to the usable boundary: 2+2+2+2+6=14 */
    CHECK_EQ(pluginfs_remove(&fs, "b"), PLUGINFS_OK); /* gap [4,6) */
    CHECK_EQ(pluginfs_remove(&fs, "d"), PLUGINFS_OK); /* a second, separate gap [8,10) */
    /* Total free = 4 blocks (two 2-block gaps), but the largest contiguous
     * run is only 2 - a 3-block request fits in aggregate, not in one run. */
    CHECK_EQ(pluginfs_free_blocks(&fs), 4u);

    uint8_t three[PLUGINFS_BLOCK_SIZE * 3];
    fill_pattern(three, sizeof(three), 7);
    uint32_t writes_before = m.table_header_writes;
    CHECK_EQ(write_whole(&fs, "e", "e.bin", three, sizeof(three), "1", NULL), PLUGINFS_OK);
    /* commit1 + commit2 (install) + plan-commit + final-commit (defrag) = 4 */
    CHECK_EQ(m.table_header_writes, writes_before + 4);
    CHECK_EQ(pluginfs_verify(&fs, "a"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "c"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "fl"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "e"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_defrag_batched_exactly_two_table_writes(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t b2[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(b2, sizeof(b2), 8);
    /* Four two-block files, then remove the 1st and 3rd - two separate gaps,
     * two files (2nd and 4th) both need to move to fully compact. */
    CHECK_EQ(write_whole(&fs, "a", "a.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(write_whole(&fs, "b", "b.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(write_whole(&fs, "c", "c.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(write_whole(&fs, "d", "d.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(pluginfs_remove(&fs, "a"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_remove(&fs, "c"), PLUGINFS_OK);

    uint32_t before = m.table_header_writes;
    CHECK_EQ(pluginfs_defragment(&fs, NULL, NULL), PLUGINFS_OK);
    CHECK_EQ(m.table_header_writes, before + 2); /* exactly plan-commit + final-commit, regardless of 2 files moving */
    CHECK_EQ(pluginfs_verify(&fs, "b"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "d"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_update_allocates_fresh_never_touches_old_until_swap(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t v1[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(v1, sizeof(v1), 10);
    CHECK_EQ(write_whole(&fs, "p", "p.bin", v1, sizeof(v1), "1", NULL), PLUGINFS_OK);
    const struct plugstore_entry *old = pluginfs_find(&fs, "p");
    CHECK(old != NULL);
    uint16_t old_start = old->start_block;

    pluginfs_write_handle_t *h = NULL;
    uint8_t v2[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(v2, sizeof(v2), 11);
    CHECK_EQ(pluginfs_write_begin(&fs, "p", "p.bin", sizeof(v2), "2", NULL, NULL, NULL, &h), PLUGINFS_OK);
    /* A new dirty entry exists at a DIFFERENT location; old bytes untouched. */
    const struct plugstore_entry *old_still = &fs.entries[0]; /* index 0 is still "p" v1 - old_idx path leaves it in place until write_end */
    CHECK(old_still->start_block == old_start);
    CHECK(old_still->flags & PLUGINFS_FLAG_OCCUPIED);
    uint8_t readback[PLUGINFS_BLOCK_SIZE * 2];
    CHECK_EQ(pluginfs_read(&fs, "p", readback, sizeof(readback)), PLUGINFS_OK);
    CHECK_EQ(memcmp(readback, v1, sizeof(v1)), 0); /* still v1 - update hasn't swapped yet */

    CHECK_EQ(pluginfs_write_chunk(&fs, h, v2, sizeof(v2)), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_end(&fs, h), PLUGINFS_OK);
    CHECK_EQ(pluginfs_read(&fs, "p", readback, sizeof(readback)), PLUGINFS_OK);
    CHECK_EQ(memcmp(readback, v2, sizeof(v2)), 0); /* now v2 */
    CHECK_EQ(fs.entry_count, 1u); /* old entry retired in the same commit */
    pluginfs_mock_free(&m);
}

static void test_update_fails_cleanly_old_copy_intact(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT); /* usable 14 */
    uint8_t v1[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(v1, sizeof(v1), 12);
    CHECK_EQ(write_whole(&fs, "p", "p.bin", v1, sizeof(v1), "1", NULL), PLUGINFS_OK);
    uint8_t filler[PLUGINFS_BLOCK_SIZE * 12];
    fill_pattern(filler, sizeof(filler), 13);
    CHECK_EQ(write_whole(&fs, "filler", "f.bin", filler, sizeof(filler), "1", NULL), PLUGINFS_OK); /* fills the rest: 2+12=14 usable, 0 free */

    uint8_t v2[PLUGINFS_BLOCK_SIZE * 3]; /* bigger than v1 - no room anywhere, even after defrag */
    fill_pattern(v2, sizeof(v2), 14);
    CHECK_EQ(write_whole(&fs, "p", "p.bin", v2, sizeof(v2), "2", NULL), PLUGINFS_ERR_NOSPACE);
    uint8_t readback[PLUGINFS_BLOCK_SIZE * 2];
    CHECK_EQ(pluginfs_read(&fs, "p", readback, sizeof(readback)), PLUGINFS_OK);
    CHECK_EQ(memcmp(readback, v1, sizeof(v1)), 0);
    CHECK_EQ(pluginfs_verify(&fs, "p"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_dirty_reclaim_on_mount(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE];
    fill_pattern(data, sizeof(data), 15);
    pluginfs_write_handle_t *h = NULL;
    CHECK_EQ(pluginfs_write_begin(&fs, "x", "x.bin", sizeof(data), "1", NULL, NULL, NULL, &h), PLUGINFS_OK);
    /* Simulate power loss right after commit1: never call write_chunk/end. */
    CHECK_EQ(fs.entry_count, 1u);
    CHECK_EQ(fs.entries[0].dirty, 1);

    pluginfs_t fs2;
    pluginfs_backend_t be = pluginfs_mock_backend(&m);
    CHECK_EQ(pluginfs_mount(&fs2, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
    CHECK_EQ(fs2.entry_count, 0u);
    CHECK(pluginfs_find(&fs2, "x") == NULL);
    CHECK_EQ(pluginfs_free_blocks(&fs2), pluginfs_free_blocks(&fs2)); /* sanity: no crash computing it */
    pluginfs_mock_free(&m);
}

static void test_manifest_roundtrip_extended_fields(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(data, sizeof(data), 16);
    CHECK_EQ(write_whole(&fs, "rt", "rt.bin", data, sizeof(data), "3.2", NULL), PLUGINFS_OK);
    const struct plugstore_entry *before = pluginfs_find(&fs, "rt");
    CHECK(before != NULL);
    struct plugstore_entry saved = *before;

    pluginfs_t fs2;
    pluginfs_backend_t be = pluginfs_mock_backend(&m);
    CHECK_EQ(pluginfs_mount(&fs2, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
    const struct plugstore_entry *after = pluginfs_find(&fs2, "rt");
    CHECK(after != NULL);
    if (after) {
        CHECK_EQ(after->start_block, saved.start_block);
        CHECK_EQ(after->block_count, saved.block_count);
        CHECK_EQ(after->dirty, saved.dirty);
        CHECK_EQ(after->length, saved.length);
        CHECK_EQ(memcmp(after->sha256, saved.sha256, PLUGINFS_SHA256_LEN), 0);
        CHECK_EQ(strcmp(after->version, "3.2"), 0);
        CHECK_EQ(after->flags, saved.flags);
    }
    pluginfs_mock_free(&m);
}

static void test_table_pingpong_recovery(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE];
    fill_pattern(data, sizeof(data), 17);
    CHECK_EQ(write_whole(&fs, "keep", "k.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);
    uint32_t seq_before = fs.table_seq;

    /* A torn write on the NEXT commit: fail exactly on the header write that
     * would make the new page valid (mock's op counting starts fresh from
     * here - set fail_after to the op count of that final write). remove()
     * does erase(1)+write(entries)+write(header) = 3 ops; fail on the 3rd. */
    m.fail_after = (int32_t)m.op_count + 3;
    CHECK_EQ(pluginfs_remove(&fs, "keep"), PLUGINFS_ERR_IO);

    pluginfs_t fs2;
    pluginfs_backend_t be = pluginfs_mock_backend(&m);
    m.fail_after = -1; /* device is back up */
    CHECK_EQ(pluginfs_mount(&fs2, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
    /* The torn page never became valid - the mount falls back to the older,
     * still-valid page: "keep" is still there. */
    CHECK(pluginfs_find(&fs2, "keep") != NULL);
    CHECK_EQ(fs2.table_seq, seq_before);
    pluginfs_mock_free(&m);
}

static void test_defrag_recovery_partial_copies(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t b2[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(b2, sizeof(b2), 18);
    CHECK_EQ(write_whole(&fs, "a", "a.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    b2[0] ^= 1; /* no two alike */
    CHECK_EQ(write_whole(&fs, "b", "b.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    b2[0] ^= 2;
    CHECK_EQ(write_whole(&fs, "c", "c.bin", b2, sizeof(b2), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(pluginfs_remove(&fs, "a"), PLUGINFS_OK); /* gap before b and c */

    /* Let the plan commit land (3 ops: erase, entries, header), then fail the first erase of c's copy:
     * each block is one erase, its bytes in 256-byte writes and one mark. */
    m.fail_after = (int32_t)m.op_count + 3 /* plan commit */ + 2 * (1 + 16 + 1) /* b's 2 blocks */ + 1 /* fail on c's first erase */;
    pluginfs_err_t err = pluginfs_defragment(&fs, NULL, NULL);
    CHECK(err != PLUGINFS_OK);

    pluginfs_t fs2;
    pluginfs_backend_t be = pluginfs_mock_backend(&m);
    m.fail_after = -1;
    CHECK_EQ(pluginfs_mount(&fs2, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
    /* Mount's own resume must finish the plan: both survivors present and valid, nothing pending. */
    CHECK(pluginfs_find(&fs2, "b") != NULL);
    CHECK(pluginfs_find(&fs2, "c") != NULL);
    CHECK_EQ(pluginfs_verify(&fs2, "b"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs2, "c"), PLUGINFS_OK);
    for (uint32_t i = 0; i < fs2.entry_count; i++) {
        CHECK(!(fs2.entries[i].flags & PLUGINFS_FLAG_PENDING_RELOCATION));
    }
    pluginfs_mock_free(&m);
}

static void test_chunk_size_independence(void) {
    pluginfs_mock_t m1, m2;
    pluginfs_t fs1, fs2;
    fresh(&m1, &fs1, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    fresh(&m2, &fs2, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[5000];
    fill_pattern(data, sizeof(data), 20);

    CHECK_EQ(write_whole(&fs1, "s", "s.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);

    pluginfs_write_handle_t *h = NULL;
    CHECK_EQ(pluginfs_write_begin(&fs2, "s", "s.bin", sizeof(data), "1", NULL, NULL, NULL, &h), PLUGINFS_OK);
    uint32_t off = 0;
    while (off < sizeof(data)) {
        uint32_t n = 1 + (off % 7); /* irregular small chunks */
        if (n > sizeof(data) - off) {
            n = sizeof(data) - off;
        }
        CHECK_EQ(pluginfs_write_chunk(&fs2, h, data + off, n), PLUGINFS_OK);
        off += n;
    }
    CHECK_EQ(pluginfs_write_end(&fs2, h), PLUGINFS_OK);

    const struct plugstore_entry *e1 = pluginfs_find(&fs1, "s");
    const struct plugstore_entry *e2 = pluginfs_find(&fs2, "s");
    CHECK(e1 != NULL && e2 != NULL);
    if (e1 && e2) {
        CHECK_EQ(memcmp(e1->sha256, e2->sha256, PLUGINFS_SHA256_LEN), 0);
        CHECK_EQ(e1->start_block, e2->start_block);
    }
    uint8_t rb1[5000], rb2[5000];
    CHECK_EQ(pluginfs_read(&fs1, "s", rb1, sizeof(rb1)), PLUGINFS_OK);
    CHECK_EQ(pluginfs_read(&fs2, "s", rb2, sizeof(rb2)), PLUGINFS_OK);
    CHECK_EQ(memcmp(rb1, rb2, sizeof(rb1)), 0);
    pluginfs_mock_free(&m1);
    pluginfs_mock_free(&m2);
}

static void test_length_mismatch_rejected(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE];
    fill_pattern(data, sizeof(data), 21);
    pluginfs_write_handle_t *h = NULL;
    CHECK_EQ(pluginfs_write_begin(&fs, "short", "s.bin", 200, "1", NULL, NULL, NULL, &h), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_chunk(&fs, h, data, 100), PLUGINFS_OK); /* only half */
    CHECK_EQ(pluginfs_write_end(&fs, h), PLUGINFS_ERR_INVALID);
    CHECK(pluginfs_find(&fs, "short") == NULL); /* never occupied */

    pluginfs_t fs2;
    pluginfs_backend_t be = pluginfs_mock_backend(&m);
    CHECK_EQ(pluginfs_mount(&fs2, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
    CHECK(pluginfs_find(&fs2, "short") == NULL); /* reclaimed */
    pluginfs_mock_free(&m);
}

static void test_checksum_mismatch_rejected(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE];
    fill_pattern(data, sizeof(data), 22);
    uint8_t wrong_expected[PLUGINFS_SHA256_LEN];
    memset(wrong_expected, 0xAB, sizeof(wrong_expected));
    CHECK_EQ(write_whole(&fs, "bad", "b.bin", data, sizeof(data), "1", wrong_expected), PLUGINFS_ERR_CORRUPT);
    CHECK(pluginfs_find(&fs, "bad") == NULL);

    pluginfs_t fs2;
    pluginfs_backend_t be = pluginfs_mock_backend(&m);
    CHECK_EQ(pluginfs_mount(&fs2, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
    CHECK(pluginfs_find(&fs2, "bad") == NULL); /* reclaimed */
    pluginfs_mock_free(&m);
}

/* A digest_ops with a `.abort` op, so pluginfs.c's digest_release() calls
 * are actually exercised somewhere in this host suite - pluginfs_mock_digest
 * itself has nothing to release and leaves `.abort` NULL (by its own
 * documented contract), so without this spy the non-NULL branch of every
 * `if (digest->abort != NULL)` in pluginfs.c would be covered by nothing
 * but a real ESP32 boot. init/update/final just delegate to the mock's own
 * (state layout-compatible) implementation; only abort is new. */
static int g_spy_abort_calls = 0;

static void spy_digest_abort(uint8_t state[PLUGINFS_DIGEST_STATE_LEN]) {
    (void) state;
    g_spy_abort_calls++;
}

static pluginfs_digest_ops_t g_spy_digest;

static void init_spy_digest(void) {
    g_spy_digest = pluginfs_mock_digest;
    g_spy_digest.abort = spy_digest_abort;
}

static void test_digest_abort_called_on_write_abort_and_short_write(void) {
    init_spy_digest();

    pluginfs_mock_t m;
    pluginfs_t fs;
    pluginfs_mock_init(&m, TEST_TOTAL_BLOCKS);
    pluginfs_mock_backend(&m);
    CHECK_EQ(pluginfs_format(&m.backend, TEST_TOTAL_BLOCKS), PLUGINFS_OK);
    CHECK_EQ(pluginfs_mount(&fs, &m.backend, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &g_spy_digest), PLUGINFS_OK);

    uint8_t data[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(data, sizeof(data), 40);

    /* pluginfs_write_abort() must call digest->abort(). */
    pluginfs_write_handle_t *h = NULL;
    g_spy_abort_calls = 0;
    CHECK_EQ(pluginfs_write_begin(&fs, "a", "a.bin", sizeof(data), "1", NULL, NULL, NULL, &h), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_chunk(&fs, h, data, 100), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_abort(&fs, h), PLUGINFS_OK);
    CHECK_EQ(g_spy_abort_calls, 1);

    /* pluginfs_write_end()'s short-write rejection must also call it - the
     * session ends here without ever reaching final(), same as abort. */
    g_spy_abort_calls = 0;
    CHECK_EQ(pluginfs_write_begin(&fs, "b", "b.bin", sizeof(data), "1", NULL, NULL, NULL, &h), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_chunk(&fs, h, data, 100), PLUGINFS_OK); /* short of sizeof(data) on purpose */
    CHECK_EQ(pluginfs_write_end(&fs, h), PLUGINFS_ERR_INVALID);
    CHECK_EQ(g_spy_abort_calls, 1);

    /* A normal, fully-written session reaches final() instead - abort must
     * NOT also fire there. */
    g_spy_abort_calls = 0;
    CHECK_EQ(write_whole(&fs, "c", "c.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(g_spy_abort_calls, 0);

    pluginfs_mock_free(&m);
}

static void test_write_abort_frees_immediately(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint32_t free_before = pluginfs_free_blocks(&fs);
    pluginfs_write_handle_t *h = NULL;
    uint8_t data[PLUGINFS_BLOCK_SIZE * 3];
    fill_pattern(data, sizeof(data), 23);
    CHECK_EQ(pluginfs_write_begin(&fs, "y", "y.bin", sizeof(data), "1", NULL, NULL, NULL, &h), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_chunk(&fs, h, data, 1000), PLUGINFS_OK);
    CHECK(pluginfs_free_blocks(&fs) < free_before); /* reserved */
    CHECK_EQ(pluginfs_write_abort(&fs, h), PLUGINFS_OK);
    CHECK_EQ(pluginfs_free_blocks(&fs), free_before); /* reclaimed immediately, no reboot needed */
    CHECK(pluginfs_find(&fs, "y") == NULL);
    /* the handle is fully closed - a fresh session can open right away */
    CHECK_EQ(write_whole(&fs, "y2", "y2.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_write_begin_rejected_while_session_open(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    pluginfs_write_handle_t *h1 = NULL, *h2 = NULL;
    uint8_t data[PLUGINFS_BLOCK_SIZE];
    fill_pattern(data, sizeof(data), 24);
    CHECK_EQ(pluginfs_write_begin(&fs, "one", "o.bin", sizeof(data), "1", NULL, NULL, NULL, &h1), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_begin(&fs, "two", "t.bin", sizeof(data), "1", NULL, NULL, NULL, &h2), PLUGINFS_ERR_BUSY);
    /* the first session is unaffected by the rejected second attempt */
    CHECK_EQ(pluginfs_write_chunk(&fs, h1, data, sizeof(data)), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_end(&fs, h1), PLUGINFS_OK);
    CHECK(pluginfs_find(&fs, "one") != NULL);
    /* now that it's closed, a new session is allowed */
    CHECK_EQ(pluginfs_write_begin(&fs, "two", "t.bin", sizeof(data), "1", NULL, NULL, NULL, &h2), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_abort(&fs, h2), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_busy_rejects_other_mutating_calls(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE];
    fill_pattern(data, sizeof(data), 25);
    CHECK_EQ(write_whole(&fs, "z", "z.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);

    pluginfs_write_handle_t *h = NULL;
    CHECK_EQ(pluginfs_write_begin(&fs, "w", "w.bin", sizeof(data), "1", NULL, NULL, NULL, &h), PLUGINFS_OK);
    CHECK_EQ(pluginfs_remove(&fs, "z"), PLUGINFS_ERR_BUSY);
    CHECK_EQ(pluginfs_defragment(&fs, NULL, NULL), PLUGINFS_ERR_BUSY);
    CHECK_EQ(pluginfs_set_trusted(&fs, "z", true), PLUGINFS_ERR_BUSY);
    CHECK_EQ(pluginfs_write_abort(&fs, h), PLUGINFS_OK);
    /* released now */
    CHECK_EQ(pluginfs_remove(&fs, "z"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_manifest_full_rejection(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, 0u); /* no reserve, so plenty of raw space; the limit hit here is entry count */
    uint8_t one[16];
    fill_pattern(one, sizeof(one), 26);
    char id[PLUGINFS_PLUGIN_ID_LEN];
    for (uint32_t i = 0; i < PLUGINFS_MAX_ENTRIES; i++) {
        snprintf(id, sizeof(id), "p%u", i);
        CHECK_EQ(write_whole(&fs, id, "p.bin", one, sizeof(one), "1", NULL), PLUGINFS_OK);
    }
    CHECK_EQ(write_whole(&fs, "overflow", "o.bin", one, sizeof(one), "1", NULL), PLUGINFS_ERR_NOMEM);
    pluginfs_mock_free(&m);
}

static void test_defensive_validation(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[16];
    fill_pattern(data, sizeof(data), 27);

    /* plugin_id with no NUL within its field width - must not be trusted as terminated */
    char unterminated[PLUGINFS_PLUGIN_ID_LEN];
    memset(unterminated, 'x', sizeof(unterminated)); /* no NUL anywhere in this buffer */
    pluginfs_write_handle_t *h = NULL;
    CHECK_EQ(pluginfs_write_begin(&fs, unterminated, "f.bin", sizeof(data), "1", NULL, NULL, NULL, &h), PLUGINFS_ERR_INVALID);

    CHECK_EQ(pluginfs_write_begin(&fs, "z", "f.bin", 0, "1", NULL, NULL, NULL, &h), PLUGINFS_ERR_INVALID); /* zero length */
    CHECK_EQ(pluginfs_write_begin(&fs, "z", "f.bin", 0xFFFFFFFFu, "1", NULL, NULL, NULL, &h), PLUGINFS_ERR_NOSPACE); /* structurally too big */

    /* a real session, then an overflow-sized chunk length must not wrap any
     * internal arithmetic - it must simply be rejected. */
    CHECK_EQ(pluginfs_write_begin(&fs, "z", "f.bin", sizeof(data), "1", NULL, NULL, NULL, &h), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_chunk(&fs, h, data, 0xFFFFFFFFu), PLUGINFS_ERR_INVALID);
    CHECK_EQ(pluginfs_write_chunk(&fs, h, data, 0xFFFFFFF0u), PLUGINFS_ERR_INVALID); /* near UINT32_MAX, still safely rejected */
    /* the session is still perfectly usable after those rejections */
    CHECK_EQ(pluginfs_write_chunk(&fs, h, data, sizeof(data)), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_end(&fs, h), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_table_sanity_quarantines_bad_entries(void) {
    /* Case 1: out-of-bounds start_block. */
    {
        pluginfs_mock_t m;
        pluginfs_mock_init(&m, TEST_TOTAL_BLOCKS);
        struct plugstore_entry bad = make_entry("oob", (uint16_t)(TEST_TOTAL_BLOCKS + 5), 1, PLUGINFS_BLOCK_SIZE, PLUGINFS_FLAG_OCCUPIED);
        write_raw_table_page(&m, 0, 1, &bad, 1);
        pluginfs_t fs;
        pluginfs_backend_t be = pluginfs_mock_backend(&m);
        CHECK_EQ(pluginfs_mount(&fs, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
        CHECK(pluginfs_find(&fs, "oob") == NULL);
        pluginfs_mock_free(&m);
    }
    /* Case 2: zero block_count. */
    {
        pluginfs_mock_t m;
        pluginfs_mock_init(&m, TEST_TOTAL_BLOCKS);
        struct plugstore_entry bad = make_entry("zero", 4, 0, 0, PLUGINFS_FLAG_OCCUPIED);
        write_raw_table_page(&m, 0, 1, &bad, 1);
        pluginfs_t fs;
        pluginfs_backend_t be = pluginfs_mock_backend(&m);
        CHECK_EQ(pluginfs_mount(&fs, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
        CHECK(pluginfs_find(&fs, "zero") == NULL);
        pluginfs_mock_free(&m);
    }
    /* Case 3: two entries with overlapping ranges - both dropped. */
    {
        pluginfs_mock_t m;
        pluginfs_mock_init(&m, TEST_TOTAL_BLOCKS);
        struct plugstore_entry e[2];
        e[0] = make_entry("ov1", 4, 3, PLUGINFS_BLOCK_SIZE * 3, PLUGINFS_FLAG_OCCUPIED);
        e[1] = make_entry("ov2", 6, 3, PLUGINFS_BLOCK_SIZE * 3, PLUGINFS_FLAG_OCCUPIED); /* overlaps e[0] at blocks 6-7 */
        write_raw_table_page(&m, 0, 1, e, 2);
        pluginfs_t fs;
        pluginfs_backend_t be = pluginfs_mock_backend(&m);
        CHECK_EQ(pluginfs_mount(&fs, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
        CHECK(pluginfs_find(&fs, "ov1") == NULL);
        CHECK(pluginfs_find(&fs, "ov2") == NULL);
        pluginfs_mock_free(&m);
    }
}

static void test_verify_pass_fail_and_manifest_corruption(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE];
    fill_pattern(data, sizeof(data), 28);
    CHECK_EQ(write_whole(&fs, "v", "v.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "v"), PLUGINFS_OK); /* untouched: pass */

    const struct plugstore_entry *e = pluginfs_find(&fs, "v");
    CHECK(e != NULL);
    uint32_t start_block = e->start_block;
    m.storage[(size_t)start_block * PLUGINFS_BLOCK_SIZE] ^= 0x01; /* bit-flip stored data */
    CHECK_EQ(pluginfs_verify(&fs, "v"), PLUGINFS_ERR_CORRUPT);

    /* Manifest corrupted independent of the data: hand-craft a table whose
     * sha256 field does not match otherwise-untouched stored bytes. */
    pluginfs_mock_t m2;
    pluginfs_mock_init(&m2, TEST_TOTAL_BLOCKS);
    pluginfs_backend_t be2 = pluginfs_mock_backend(&m2);
    CHECK_EQ(be2.erase(be2.ctx, PLUGINFS_TABLE_PAGES, 1), 0);
    uint8_t good[PLUGINFS_BLOCK_SIZE];
    fill_pattern(good, sizeof(good), 29);
    CHECK_EQ(be2.write(be2.ctx, PLUGINFS_TABLE_PAGES, 0, good, sizeof(good)), 0);
    struct plugstore_entry me = make_entry("m", (uint16_t)PLUGINFS_TABLE_PAGES, 1, PLUGINFS_BLOCK_SIZE, PLUGINFS_FLAG_OCCUPIED);
    memset(me.sha256, 0x77, sizeof(me.sha256)); /* deliberately wrong - real data hashes to something else */
    write_raw_table_page(&m2, 0, 1, &me, 1);
    pluginfs_t fs2;
    CHECK_EQ(pluginfs_mount(&fs2, &be2, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs2, "m"), PLUGINFS_ERR_CORRUPT); /* the manifest's own sha256 is what's wrong here, not the bytes */
    pluginfs_mock_free(&m);
    pluginfs_mock_free(&m2);
}

static void test_trusted_default_roundtrip_and_verify_clears_it(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE];
    fill_pattern(data, sizeof(data), 30);
    CHECK_EQ(write_whole(&fs, "t", "t.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);
    CHECK(!pluginfs_is_trusted(&fs, "t")); /* fresh install: untrusted by default */

    CHECK_EQ(pluginfs_set_trusted(&fs, "t", true), PLUGINFS_OK);
    CHECK(pluginfs_is_trusted(&fs, "t"));

    pluginfs_t fs2;
    pluginfs_backend_t be = pluginfs_mock_backend(&m);
    CHECK_EQ(pluginfs_mount(&fs2, &be, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest), PLUGINFS_OK);
    CHECK(pluginfs_is_trusted(&fs2, "t")); /* survives a remount */

    CHECK_EQ(write_whole(&fs2, "t", "t.bin", data, sizeof(data), "2", NULL), PLUGINFS_OK);
    CHECK(!pluginfs_is_trusted(&fs2, "t")); /* @req PLG-150: a new copy of an id was never allowed */
    CHECK_EQ(pluginfs_set_trusted(&fs2, "t", true), PLUGINFS_OK);

    const struct plugstore_entry *e = pluginfs_find(&fs2, "t");
    m.storage[(size_t)e->start_block * PLUGINFS_BLOCK_SIZE] ^= 0x01;
    CHECK_EQ(pluginfs_verify(&fs2, "t"), PLUGINFS_ERR_CORRUPT);
    CHECK(!pluginfs_is_trusted(&fs2, "t")); /* verify() failing clears trust */
    pluginfs_mock_free(&m);
}

static void test_trusted_survives_defrag_relocation(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t b3[PLUGINFS_BLOCK_SIZE * 3];
    fill_pattern(b3, sizeof(b3), 31);
    CHECK_EQ(write_whole(&fs, "a", "a.bin", b3, sizeof(b3), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(write_whole(&fs, "b", "b.bin", b3, sizeof(b3), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(pluginfs_set_trusted(&fs, "b", true), PLUGINFS_OK);
    CHECK_EQ(pluginfs_remove(&fs, "a"), PLUGINFS_OK); /* gap in front of b - defrag will want to move it */

    CHECK_EQ(pluginfs_defragment(&fs, NULL, NULL), PLUGINFS_OK);
    const struct plugstore_entry *e = pluginfs_find(&fs, "b");
    CHECK(e != NULL);
    if (e) {
        CHECK_EQ(e->start_block, (uint16_t)PLUGINFS_TABLE_PAGES); /* actually moved */
    }
    CHECK(pluginfs_is_trusted(&fs, "b"));
    CHECK_EQ(pluginfs_verify(&fs, "b"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

/* ================= PLG-47: multi-member sets and the live-mapping hook ================= */

/* Streams a whole file into a session pluginfs_write_resume() already
 * opened - the resume-side counterpart of write_whole() above, which always
 * opens its own session via pluginfs_write_begin(). */
static pluginfs_err_t stream_whole(pluginfs_t *fs, pluginfs_write_handle_t *h,
                                    const void *data, uint32_t len) {
    pluginfs_err_t err = pluginfs_write_chunk(fs, h, data, len);
    if (err != PLUGINFS_OK) {
        pluginfs_write_abort(fs, h);
        return err;
    }
    return pluginfs_write_end(fs, h);
}

static void test_write_begin_set_reserves_every_member_before_any_streams(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT); /* usable 14 blocks */
    uint8_t da[PLUGINFS_BLOCK_SIZE * 2], db[PLUGINFS_BLOCK_SIZE * 3];
    fill_pattern(da, sizeof(da), 50);
    fill_pattern(db, sizeof(db), 51);

    pluginfs_set_member_t members[2] = {
        { "dep-a", "dep-a.wasm", sizeof(da), "1", NULL },
        { "dep-b", "dep-b.wasm", sizeof(db), "1", NULL },
    };
    uint32_t writes_before = m.table_header_writes;
    CHECK_EQ(pluginfs_write_begin_set(&fs, members, 2, NULL, NULL), PLUGINFS_OK);
    /* Exactly one table write reserves both members at once - not one per
     * member. Nothing here is fragmented (a fresh partition), so this is
     * the plain first-fit-stages-cleanly path with no defrag involved. */
    CHECK_EQ(m.table_header_writes, writes_before + 1);
    /* Not yet occupied, not yet found by the ordinary lookup - a
     * reservation, not an install. */
    CHECK(pluginfs_find(&fs, "dep-a") == NULL);
    CHECK(pluginfs_find(&fs, "dep-b") == NULL);
    CHECK(pluginfs_find_reserved(&fs, "dep-a") != NULL);
    CHECK(pluginfs_find_reserved(&fs, "dep-b") != NULL);
    /* Reservations do not overlap - two real, distinct block runs.
     * ranges_overlap() itself is pluginfs.c-internal (static); this is the
     * same a_start<b_end && b_start<a_end test written out locally. */
    const struct plugstore_entry *ra = pluginfs_find_reserved(&fs, "dep-a");
    const struct plugstore_entry *rb = pluginfs_find_reserved(&fs, "dep-b");
    if (ra && rb) {
        uint32_t a_start = ra->start_block, a_end = a_start + ra->block_count;
        uint32_t b_start = rb->start_block, b_end = b_start + rb->block_count;
        CHECK(!(a_start < b_end && b_start < a_end));
    }

    /* Streaming each member via resume() finishes the install exactly like
     * an ordinary write_begin()/chunk/end session would. */
    pluginfs_write_handle_t *ha = NULL, *hb = NULL;
    CHECK_EQ(pluginfs_write_resume(&fs, "dep-a", NULL, &ha), PLUGINFS_OK);
    CHECK_EQ(stream_whole(&fs, ha, da, sizeof(da)), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_resume(&fs, "dep-b", NULL, &hb), PLUGINFS_OK);
    CHECK_EQ(stream_whole(&fs, hb, db, sizeof(db)), PLUGINFS_OK);

    CHECK(pluginfs_find(&fs, "dep-a") != NULL);
    CHECK(pluginfs_find(&fs, "dep-b") != NULL);
    CHECK_EQ(pluginfs_verify(&fs, "dep-a"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "dep-b"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

/* PLG-47's own accepted-when: "a set where only some members fit is refused
 * as a whole, not partially applied." Constructs a real two-member set where
 * the first member alone would fit comfortably and the second cannot fit at
 * all (even after defrag, since there simply is not enough aggregate usable
 * space), and checks that NEITHER member is left reserved afterward - the
 * partial-application failure mode this call exists to prevent. */
static void test_write_begin_set_all_or_nothing_on_partial_fit(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT); /* usable 14 blocks total */

    pluginfs_set_member_t members[2] = {
        { "small", "small.wasm", PLUGINFS_BLOCK_SIZE * 2, "1", NULL },   /* 2 blocks - fits alone, easily */
        { "huge",  "huge.wasm",  PLUGINFS_BLOCK_SIZE * 20, "1", NULL },  /* 20 blocks - more than the whole usable region */
    };
    uint32_t writes_before = m.table_header_writes;
    CHECK_EQ(pluginfs_write_begin_set(&fs, members, 2, NULL, NULL), PLUGINFS_ERR_NOSPACE);
    /* "huge" alone could never fit (could_ever_fit()), refused in the
     * up-front validation pass - before fs->busy is even taken, let alone
     * anything staged or committed. Nothing reserved for either id. */
    CHECK(pluginfs_find_reserved(&fs, "small") == NULL);
    CHECK(pluginfs_find_reserved(&fs, "huge") == NULL);
    CHECK(pluginfs_find(&fs, "small") == NULL);
    CHECK(pluginfs_find(&fs, "huge") == NULL);
    CHECK_EQ(pluginfs_free_blocks(&fs), 14u); /* exactly as before the call - nothing consumed */
    /* Zero table writes - PLG-47's own admission check stages the whole
     * batch in memory and commits at most once; a set refused this early
     * never reaches even that one commit. */
    CHECK_EQ(m.table_header_writes, writes_before);
    /* fs is usable again immediately - not left busy or half-open. */
    uint8_t one[1] = { 1 };
    CHECK_EQ(write_whole(&fs, "after", "after.bin", one, 1, "1", NULL), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

/* Two members that would each individually fit somewhere, but not together -
 * the true "genuinely out of aggregate space" refusal (mirrors
 * test_reject_genuinely_full_even_after_defrag()'s single-item shape),
 * refused with zero table writes and no defrag even attempted, since
 * summing the need up front is cheaper than ever finding out the hard way. */
static void test_write_begin_set_aggregate_shortage_refused_with_no_writes(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT); /* usable 14 blocks */

    pluginfs_set_member_t members[2] = {
        { "big-a", "big-a.wasm", PLUGINFS_BLOCK_SIZE * 8, "1", NULL }, /* 8 blocks - fits alone */
        { "big-b", "big-b.wasm", PLUGINFS_BLOCK_SIZE * 8, "1", NULL }, /* 8 blocks - fits alone, but 8+8=16 > 14 usable */
    };
    uint32_t writes_before = m.table_header_writes;
    CHECK_EQ(pluginfs_write_begin_set(&fs, members, 2, NULL, NULL), PLUGINFS_ERR_NOSPACE);
    CHECK_EQ(m.table_header_writes, writes_before); /* no defrag attempted - genuinely too large in aggregate */
    CHECK(pluginfs_find_reserved(&fs, "big-a") == NULL);
    CHECK(pluginfs_find_reserved(&fs, "big-b") == NULL);
    pluginfs_mock_free(&m);
}

/* The fragmentation-caused retry path: two gaps too small individually for
 * what this batch needs, exactly the shape
 * test_defrag_triggers_on_fragmentation() already proves triggers a single
 * item's defrag, now driving pluginfs_write_begin_set()'s own one-defrag-
 * and-retry-the-whole-batch-once path instead. */
static void test_write_begin_set_defrags_once_then_succeeds(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    build_abcd_fl_fragmented(&m, &fs); /* two 2-block gaps; largest contiguous run is 2 */

    /* member[0] needs 3 blocks - fits in neither 2-block gap alone, so
     * staging fails on the very first member and a real defrag runs before
     * anything is retried. */
    pluginfs_set_member_t members[2] = {
        { "e1", "e1.wasm", PLUGINFS_BLOCK_SIZE * 3, "1", NULL },
        { "e2", "e2.wasm", PLUGINFS_BLOCK_SIZE * 1, "1", NULL },
    };
    uint32_t writes_before = m.table_header_writes;
    CHECK_EQ(pluginfs_write_begin_set(&fs, members, 2, NULL, NULL), PLUGINFS_OK);
    /* plan-commit + final-commit (the one real defrag pass) + the one
     * reservation commit for both members at once = exactly 3, regardless
     * of the batch having two members. */
    CHECK_EQ(m.table_header_writes, writes_before + 3);
    CHECK(pluginfs_find_reserved(&fs, "e1") != NULL);
    CHECK(pluginfs_find_reserved(&fs, "e2") != NULL);
    CHECK_EQ(pluginfs_verify(&fs, "a"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "c"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "fl"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_write_begin_set_rejects_duplicate_or_already_occupied(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t one[1] = { 7 };
    CHECK_EQ(write_whole(&fs, "existing", "e.bin", one, 1, "1", NULL), PLUGINFS_OK);

    pluginfs_set_member_t dup[2] = {
        { "x", "x.wasm", 1, "1", NULL },
        { "x", "x.wasm", 1, "1", NULL }, /* same id twice */
    };
    uint32_t writes_before = m.table_header_writes;
    CHECK_EQ(pluginfs_write_begin_set(&fs, dup, 2, NULL, NULL), PLUGINFS_ERR_INVALID);
    CHECK_EQ(m.table_header_writes, writes_before); /* refused before anything was reserved */

    pluginfs_set_member_t already[1] = {
        { "existing", "e2.wasm", 1, "1", NULL }, /* already occupied - not a fresh install */
    };
    CHECK_EQ(pluginfs_write_begin_set(&fs, already, 1, NULL, NULL), PLUGINFS_ERR_INVALID);
    CHECK_EQ(m.table_header_writes, writes_before);
    pluginfs_mock_free(&m);
}

static void test_write_resume_rejects_unreserved_id(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    pluginfs_write_handle_t *h = NULL;
    CHECK_EQ(pluginfs_write_resume(&fs, "nothing-reserved-this", NULL, &h), PLUGINFS_ERR_NOTFOUND);
    pluginfs_mock_free(&m);
}

/* A halt-entry hook that refuses to let a named plugin id's blocks move -
 * the host-tier stand-in for "something holds a live WAMR mapping into
 * this", the same way this whole file stands in for real flash. */
static bool refuse_one_ctx_id(void *ctx, const char *plugin_id) {
    const char *refuse = (const char *) ctx;
    return strcmp(plugin_id, refuse) != 0; /* true (movable) for everyone but the refused id */
}

static int g_halt_entry_calls;
static bool counting_refuse_one(void *ctx, const char *plugin_id) {
    g_halt_entry_calls++;
    return refuse_one_ctx_id(ctx, plugin_id);
}

/* PLG-47's own accepted-when: "a plugin holding a live zero-copy mapping
 * into a block defrag needs to relocate is stopped before that block moves;
 * defrag never relocates a block still mapped." Builds the exact
 * fragmentation shape test_defrag_triggers_on_fragmentation() already proves
 * triggers a defrag and would normally free a contiguous 3-block run, then
 * registers a hook that refuses to let "c" move. "c" sits between the two
 * gaps this defrag would otherwise merge, so refusing it is not a free
 * lunch: the installing write_begin() for "e" still fails with NOSPACE
 * (the two gaps stay separate, never merging into the 3-block run "e"
 * needs) - the honest consequence of "cannot get exclusive access", not a
 * best-effort partial success. What the hook does buy: "c"'s blocks
 * genuinely never move, even though "fl" (not refused) still does as part
 * of the same attempted pass, and every entry's bytes stay intact either
 * way - a refused relocation is not a corrupted one. */
static void test_halt_entry_hook_stops_defrag_from_relocating_mapped_entry(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    build_abcd_fl_fragmented(&m, &fs);
    uint16_t c_start_before = pluginfs_find(&fs, "c")->start_block;
    g_halt_entry_calls = 0;
    pluginfs_set_halt_entry_hook(&fs, counting_refuse_one, (void *) "c");

    uint8_t three[PLUGINFS_BLOCK_SIZE * 3];
    fill_pattern(three, sizeof(three), 62);
    /* "c" pinned in between the two gaps means they can never merge into
     * one 3-block run - the request genuinely cannot be satisfied, and
     * says so, rather than moving "c" anyway to make it work. */
    CHECK_EQ(write_whole(&fs, "e", "e.bin", three, sizeof(three), "1", NULL), PLUGINFS_ERR_NOSPACE);

    CHECK(g_halt_entry_calls >= 1); /* the hook was actually consulted */
    const struct plugstore_entry *c = pluginfs_find(&fs, "c");
    CHECK(c != NULL);
    if (c) {
        CHECK_EQ(c->start_block, c_start_before); /* refused - never moved */
    }
    /* "fl" was not refused, and the plan still moved it as part of the same
     * attempted pass even though the overall request ultimately failed -
     * defrag is a real attempt, not a speculative dry run. Every entry's
     * bytes stay intact regardless. */
    const struct plugstore_entry *fl = pluginfs_find(&fs, "fl");
    CHECK(fl != NULL);
    if (fl) {
        CHECK(fl->start_block != 10); /* moved, since fl was allowed to */
    }
    CHECK_EQ(pluginfs_verify(&fs, "a"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "c"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "fl"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

/* The hook is optional and additive: registering one that allows every
 * relocation reproduces test_defrag_triggers_on_fragmentation()'s own
 * result exactly - "e" still installs by triggering a defrag that moves
 * both fragmented entries, same as with no hook at all. */
static bool allow_everyone(void *ctx, const char *plugin_id) {
    (void) ctx; (void) plugin_id;
    return true;
}

static void test_halt_entry_hook_allowing_everyone_matches_no_hook(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    build_abcd_fl_fragmented(&m, &fs);
    pluginfs_set_halt_entry_hook(&fs, allow_everyone, NULL);

    uint8_t three[PLUGINFS_BLOCK_SIZE * 3];
    fill_pattern(three, sizeof(three), 72);
    CHECK_EQ(write_whole(&fs, "e", "e.bin", three, sizeof(three), "1", NULL), PLUGINFS_OK);
    /* "a" (2 blocks) was already exactly at the front and never needed to
     * move; "c" compacts in right behind it - the same result the no-hook
     * case (test_defrag_triggers_on_fragmentation()) produces, since
     * allowing everyone is exactly the "no hook" default's own behavior. */
    CHECK_EQ(pluginfs_find(&fs, "c")->start_block, (uint16_t) (PLUGINFS_TABLE_PAGES + 2));
    pluginfs_mock_free(&m);
}

/* @req PLG-49 - a pinned entry's bytes must not change under the app running
 * them, whoever the writer is: write_begin() and remove() consult the same
 * hook defrag does. */
static void test_halt_entry_hook_refuses_writers_of_a_pinned_id(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(data, sizeof(data), 91);
    CHECK_EQ(write_whole(&fs, "lent", "lent.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);
    uint16_t start = pluginfs_find(&fs, "lent")->start_block;
    pluginfs_set_halt_entry_hook(&fs, refuse_one_ctx_id, (void *) "lent");

    pluginfs_write_handle_t *wh = NULL;
    CHECK_EQ(pluginfs_write_begin(&fs, "lent", "lent.bin", sizeof(data), "2", NULL, NULL, NULL, &wh), PLUGINFS_ERR_PINNED);
    CHECK(!fs.busy);
    CHECK_EQ(pluginfs_remove(&fs, "lent"), PLUGINFS_ERR_PINNED);
    /* the hook also names an id nothing has stored yet: a host */
    pluginfs_set_halt_entry_hook(&fs, refuse_one_ctx_id, (void *) "host");
    CHECK_EQ(pluginfs_write_begin(&fs, "host", "host.bin", sizeof(data), "1", NULL, NULL, NULL, &wh), PLUGINFS_ERR_PINNED);
    CHECK(!fs.busy);
    CHECK_EQ(pluginfs_find(&fs, "lent")->start_block, start);
    CHECK_EQ(pluginfs_verify(&fs, "lent"), PLUGINFS_OK);

    pluginfs_set_member_t set[1] = {{ .plugin_id = "host", .filename = "host.bin", .total_length = sizeof(data), .version = "1" }};
    CHECK_EQ(pluginfs_write_begin_set(&fs, set, 1, NULL, NULL), PLUGINFS_ERR_PINNED);
    pluginfs_set_halt_entry_hook(&fs, allow_everyone, NULL);
    CHECK_EQ(pluginfs_write_begin_set(&fs, set, 1, NULL, NULL), PLUGINFS_OK);
    pluginfs_set_halt_entry_hook(&fs, refuse_one_ctx_id, (void *) "host");
    CHECK_EQ(pluginfs_write_resume(&fs, "host", NULL, &wh), PLUGINFS_ERR_PINNED);
    CHECK(!fs.busy);

    pluginfs_set_halt_entry_hook(&fs, allow_everyone, NULL);
    CHECK_EQ(pluginfs_remove(&fs, "lent"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

static void test_defrag_invariant_query_and_refusal(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    CHECK(pluginfs_check_defrag_invariant(&fs)); /* nothing installed: trivially true */

    /* Hand-poke fs->entries to construct states no honest reserve config
     * would produce through the public API, so the pure query function can
     * be checked directly against both a holding and a violated case. */
    fs.entries[0] = make_entry("modest", (uint16_t)fs.data_start_block, 2, 1, PLUGINFS_FLAG_OCCUPIED);
    fs.entry_count = 1;
    CHECK(pluginfs_check_defrag_invariant(&fs)); /* free = data_block_count-2, comfortably >= largest(2) */

    /* One entry consuming almost the whole data region: nowhere near enough
     * free space to ever hold a second copy of itself for a relocation. */
    fs.entries[0] = make_entry("huge", (uint16_t)fs.data_start_block, (uint16_t)(fs.data_block_count - 1), 1, PLUGINFS_FLAG_OCCUPIED);
    fs.entry_count = 1;
    CHECK(!pluginfs_check_defrag_invariant(&fs)); /* free = 1, largest = data_block_count-1 */

    uint32_t writes_before = m.table_header_writes;
    CHECK_EQ(pluginfs_defragment(&fs, NULL, NULL), PLUGINFS_ERR_NOSPACE);
    CHECK_EQ(m.table_header_writes, writes_before); /* refused before writing anything */
    pluginfs_mock_free(&m);
}

static void test_remove_frees_blocks(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE * 2];
    fill_pattern(data, sizeof(data), 32);
    uint32_t free_before = pluginfs_free_blocks(&fs);
    CHECK_EQ(write_whole(&fs, "r", "r.bin", data, sizeof(data), "1", NULL), PLUGINFS_OK);
    CHECK(pluginfs_free_blocks(&fs) < free_before);
    CHECK_EQ(pluginfs_remove(&fs, "r"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_free_blocks(&fs), free_before);
    CHECK(pluginfs_find(&fs, "r") == NULL);
    CHECK_EQ(pluginfs_remove(&fs, "r"), PLUGINFS_ERR_NOTFOUND);
    pluginfs_mock_free(&m);
}

/* ================= torn-write sweeps =================
 *
 * Each sweep replays one operation under progressively increasing
 * fail_after, remounts fresh after every attempt, and checks the one
 * invariant documented at the top of this file. See run_sweep_point(). */

static void assert_mount_recovers_cleanly(pluginfs_mock_t *m, uint32_t total_blocks, uint32_t reserve_pct,
                                           const char **must_survive_ids, uint32_t must_survive_count) {
    g_torn_write_checks++;
    pluginfs_t fs;
    pluginfs_backend_t be = pluginfs_mock_backend(m);
    int32_t saved_fail_after = m->fail_after;
    m->fail_after = -1; /* the device is back up for the reboot itself */
    pluginfs_err_t mount_err = pluginfs_mount(&fs, &be, total_blocks, reserve_pct, &pluginfs_mock_digest);
    CHECK_EQ(mount_err, PLUGINFS_OK);
    if (mount_err != PLUGINFS_OK) {
        m->fail_after = saved_fail_after;
        return;
    }
    /* Nothing occupied may fail to verify - "looks installed but the bytes don't check out" is the one state that must never happen. */
    for (uint32_t i = 0; i < fs.entry_count; i++) {
        if (fs.entries[i].flags & PLUGINFS_FLAG_OCCUPIED) {
            CHECK_EQ(pluginfs_verify(&fs, fs.entries[i].plugin_id), PLUGINFS_OK);
        }
        CHECK(!(fs.entries[i].flags & PLUGINFS_FLAG_PENDING_RELOCATION)); /* mount always finishes a pending plan */
        CHECK_EQ(fs.entries[i].dirty, 0); /* mount always reclaims dirty entries */
    }
    for (uint32_t i = 0; i < must_survive_count; i++) {
        CHECK(pluginfs_find(&fs, must_survive_ids[i]) != NULL);
    }
    m->fail_after = saved_fail_after;
}

/* Sweeps fail_after from 1 up through a generous upper bound (past any real
 * op count any operation in this suite takes - extra iterations are inert
 * once the op fully succeeds under a fail_after larger than its own op
 * count), replaying `op` against a freshly mounted device each time and
 * checking the recovery invariant after every single point. */
static void sweep_torn_writes(uint32_t total_blocks, uint32_t reserve_pct,
                               void (*op)(pluginfs_t *fs, void *ctx), void *ctx,
                               const char **must_survive_ids, uint32_t must_survive_count) {
    for (uint32_t n = 1; n <= 40; n++) {
        pluginfs_mock_t local;
        pluginfs_t fs;
        pluginfs_mock_init(&local, total_blocks);
        pluginfs_backend_t be = pluginfs_mock_backend(&local);
        pluginfs_format(&be, total_blocks);
        pluginfs_mount(&fs, &be, total_blocks, reserve_pct, &pluginfs_mock_digest);
        local.fail_after = (int32_t)n;
        op(&fs, ctx);
        assert_mount_recovers_cleanly(&local, total_blocks, reserve_pct, must_survive_ids, must_survive_count);
        pluginfs_mock_free(&local);
    }
}

static void op_install(pluginfs_t *fs, void *ctx) {
    (void)ctx;
    uint8_t data[PLUGINFS_BLOCK_SIZE * 3];
    fill_pattern(data, sizeof(data), 40);
    write_whole(fs, "sw", "sw.bin", data, sizeof(data), "1", NULL);
}

static void op_streaming_multi_chunk(pluginfs_t *fs, void *ctx) {
    (void)ctx;
    uint8_t data[PLUGINFS_BLOCK_SIZE * 2 + 500];
    fill_pattern(data, sizeof(data), 41);
    pluginfs_write_handle_t *h = NULL;
    if (pluginfs_write_begin(fs, "sw", "sw.bin", sizeof(data), "1", NULL, NULL, NULL, &h) != PLUGINFS_OK) {
        return;
    }
    uint32_t off = 0;
    while (off < sizeof(data)) {
        uint32_t n = 900;
        if (n > sizeof(data) - off) {
            n = sizeof(data) - off;
        }
        if (pluginfs_write_chunk(fs, h, data + off, n) != PLUGINFS_OK) {
            return; /* session left open on flash as dirty - exactly what the sweep is checking recovers cleanly */
        }
        off += n;
    }
    pluginfs_write_end(fs, h);
}

static void sweep_update_torn_writes(uint32_t total_blocks, uint32_t reserve_pct) {
    const char *survivors_v1[] = { "sw" };
    for (uint32_t n = 1; n <= 40; n++) {
        pluginfs_mock_t local;
        pluginfs_t fs;
        pluginfs_mock_init(&local, total_blocks);
        pluginfs_backend_t be = pluginfs_mock_backend(&local);
        pluginfs_format(&be, total_blocks);
        pluginfs_mount(&fs, &be, total_blocks, reserve_pct, &pluginfs_mock_digest);
        uint8_t v1[PLUGINFS_BLOCK_SIZE * 2];
        fill_pattern(v1, sizeof(v1), 42);
        write_whole(&fs, "sw", "sw.bin", v1, sizeof(v1), "1", NULL); /* fault-free */
        uint8_t v2[PLUGINFS_BLOCK_SIZE * 2];
        fill_pattern(v2, sizeof(v2), 43);
        local.fail_after = (int32_t)local.op_count + (int32_t)n;
        write_whole(&fs, "sw", "sw.bin", v2, sizeof(v2), "2", NULL);
        /* Either v1 survived untouched, or v2 fully replaced it - either way
         * "sw" must be present and valid; content is whichever version won. */
        assert_mount_recovers_cleanly(&local, total_blocks, reserve_pct, survivors_v1, 1);
        pluginfs_mock_free(&local);
    }
}

static void sweep_defrag_torn_writes(uint32_t total_blocks, uint32_t reserve_pct) {
    const char *survivors[] = { "a", "c" }; /* pre-existing, already-settled entries must never be lost */
    for (uint32_t n = 1; n <= 40; n++) {
        pluginfs_mock_t local;
        pluginfs_t fs;
        pluginfs_mock_init(&local, total_blocks);
        pluginfs_backend_t be = pluginfs_mock_backend(&local);
        pluginfs_format(&be, total_blocks);
        pluginfs_mount(&fs, &be, total_blocks, reserve_pct, &pluginfs_mock_digest);
        uint8_t b3[PLUGINFS_BLOCK_SIZE * 3];
        fill_pattern(b3, sizeof(b3), 44);
        write_whole(&fs, "a", "a.bin", b3, sizeof(b3), "1", NULL);
        write_whole(&fs, "b", "b.bin", b3, sizeof(b3), "1", NULL);
        write_whole(&fs, "c", "c.bin", b3, sizeof(b3), "1", NULL);
        pluginfs_remove(&fs, "b");
        local.fail_after = (int32_t)local.op_count + (int32_t)n;
        pluginfs_defragment(&fs, NULL, NULL);
        assert_mount_recovers_cleanly(&local, total_blocks, reserve_pct, survivors, 2);
        pluginfs_mock_free(&local);
    }
}

/* ================= main ================= */

/* ---- compaction: every step can be the last one before the power goes ---- */

#define MOVED_APPS 3u
static const struct { const char *id; uint32_t length; } MOVED[MOVED_APPS] = {
    { "big", PLUGINFS_BLOCK_SIZE * 5 - 100 }, /* longer than the gap */
    { "same", PLUGINFS_BLOCK_SIZE * 4 },      /* every block alike */
    { "end", PLUGINFS_BLOCK_SIZE + 7 },
};

static void moved_bytes(uint32_t index, uint8_t *out) {
    if (index == 1) {
        memset(out, 0x5A, MOVED[index].length);
    } else {
        for (uint32_t i = 0; i < MOVED[index].length; i++) {
            out[i] = (uint8_t)(i * 7 + (i >> 12) * 31 + index);
        }
    }
}

static void gap_before_moved_apps(pluginfs_mock_t *m, pluginfs_t *fs) {
    static uint8_t bytes[PLUGINFS_BLOCK_SIZE * 5];
    fresh(m, fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    CHECK_EQ(write_whole(fs, "gap", "gap.bin", bytes, PLUGINFS_BLOCK_SIZE * 2, "1", NULL), PLUGINFS_OK);
    for (uint32_t i = 0; i < MOVED_APPS; i++) {
        moved_bytes(i, bytes);
        CHECK_EQ(write_whole(fs, MOVED[i].id, "app.bin", bytes, MOVED[i].length, "1", NULL), PLUGINFS_OK);
    }
    CHECK_EQ(pluginfs_remove(fs, "gap"), PLUGINFS_OK);
}

static bool moved_app_intact(const pluginfs_t *fs, uint32_t index) {
    static uint8_t expected[PLUGINFS_BLOCK_SIZE * 5], stored[PLUGINFS_BLOCK_SIZE * 5];
    moved_bytes(index, expected);
    return pluginfs_read(fs, MOVED[index].id, stored, sizeof(stored)) == PLUGINFS_OK &&
           memcmp(stored, expected, MOVED[index].length) == 0;
}

static pluginfs_err_t mount_again(pluginfs_mock_t *m, pluginfs_t *fs) {
    return pluginfs_mount(fs, &m->backend, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest);
}

static void check_moved_apps(const pluginfs_t *fs, bool packed) {
    for (uint32_t i = 0; i < MOVED_APPS; i++) {
        CHECK(moved_app_intact(fs, i));
    }
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        CHECK(!(fs->entries[i].flags & PLUGINFS_FLAG_PENDING_RELOCATION));
    }
    if (packed) {
        CHECK_EQ(pluginfs_find(fs, "big")->start_block, PLUGINFS_TABLE_PAGES);
    }
}

/* The first cut stops the compaction, the second one the mount that resumes it. */
static void sweep_compaction_cuts(bool tear) {
    for (int32_t first = 1;; first++) {
        bool completed = false;
        for (int32_t second = 0;; second++) {
            pluginfs_mock_t m;
            pluginfs_t fs;
            gap_before_moved_apps(&m, &fs);
            m.tear = tear;
            m.fail_after = (int32_t)m.op_count + first;
            completed = pluginfs_defragment(&fs, NULL, NULL) == PLUGINFS_OK;
            bool cut_again = false;
            if (!completed && second > 0) {
                m.fail_after = (int32_t)m.op_count + second;
                uint32_t limit = (uint32_t)m.fail_after;
                (void)mount_again(&m, &fs);
                cut_again = m.op_count >= limit;
            }
            m.fail_after = -1;
            CHECK_EQ(mount_again(&m, &fs), PLUGINFS_OK);
            check_moved_apps(&fs, completed);
            g_torn_write_checks++;
            pluginfs_mock_free(&m);
            if (completed || g_failures > 20 || (second > 0 && !cut_again)) {
                break;
            }
        }
        if (completed || g_failures > 20) {
            break;
        }
    }
}

/* The flash fails for a moment and the panel stays on: the next change finishes the moves first. */
static void test_compaction_finishes_without_a_restart(void) {
    for (int32_t cut = 1;; cut++) {
        pluginfs_mock_t m;
        pluginfs_t fs;
        uint8_t block[PLUGINFS_BLOCK_SIZE];
        fill_pattern(block, sizeof(block), 9);
        gap_before_moved_apps(&m, &fs);
        m.fail_after = (int32_t)m.op_count + cut;
        bool completed = pluginfs_defragment(&fs, NULL, NULL) == PLUGINFS_OK;
        m.fail_after = -1;
        CHECK_EQ(write_whole(&fs, "new", "new.bin", block, sizeof(block), "1", NULL), PLUGINFS_OK);
        check_moved_apps(&fs, false);
        CHECK_EQ(pluginfs_verify(&fs, "new"), PLUGINFS_OK);
        pluginfs_mock_free(&m);
        if (completed || g_failures > 20) {
            break;
        }
    }
}

/* An app whose stored bytes do not match its digest stays where it is; the others are packed around it. */
static void test_compaction_leaves_a_mismatched_app_in_place(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    gap_before_moved_apps(&m, &fs);
    uint16_t place = pluginfs_find(&fs, "same")->start_block;
    m.storage[(size_t)place * PLUGINFS_BLOCK_SIZE + 9] ^= 1;
    CHECK_EQ(pluginfs_defragment(&fs, NULL, NULL), PLUGINFS_OK);
    CHECK_EQ(mount_again(&m, &fs), PLUGINFS_OK);
    CHECK_EQ(pluginfs_find(&fs, "same")->start_block, place);
    CHECK_EQ(pluginfs_find(&fs, "big")->start_block, PLUGINFS_TABLE_PAGES);
    CHECK(moved_app_intact(&fs, 0));
    CHECK(moved_app_intact(&fs, 2));
    CHECK_EQ(pluginfs_remove(&fs, "same"), PLUGINFS_OK);
    pluginfs_mock_free(&m);
}

/* A planned move whose bytes are in neither place gives up that one app; the rest of the store stays usable. */
static void test_mount_drops_only_the_unrecoverable_app(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    gap_before_moved_apps(&m, &fs);
    m.fail_after = (int32_t)m.op_count + 4; /* the plan is stored, nothing is copied */
    CHECK(pluginfs_defragment(&fs, NULL, NULL) != PLUGINFS_OK);
    m.fail_after = -1;
    m.storage[(size_t)fs.entries[0].start_block * PLUGINFS_BLOCK_SIZE + 9] ^= 1;
    CHECK_EQ(mount_again(&m, &fs), PLUGINFS_OK);
    CHECK(pluginfs_find(&fs, "big") == NULL);
    CHECK(moved_app_intact(&fs, 1));
    CHECK(moved_app_intact(&fs, 2));
    static uint8_t bytes[PLUGINFS_BLOCK_SIZE * 5];
    moved_bytes(0, bytes);
    CHECK_EQ(write_whole(&fs, "big", "app.bin", bytes, MOVED[0].length, "2", NULL), PLUGINFS_OK);
    CHECK_EQ(mount_again(&m, &fs), PLUGINFS_OK);
    check_moved_apps(&fs, false);
    pluginfs_mock_free(&m);
}

/* Space held for an app of a set that has not arrived yet is not given to a moved app. */
static void test_compaction_keeps_reserved_space(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    static uint8_t bytes[PLUGINFS_BLOCK_SIZE * 2];
    pluginfs_set_member_t member = { "later", "l.bin", sizeof(bytes), "1", NULL };
    CHECK_EQ(write_whole(&fs, "x", "x.bin", bytes, PLUGINFS_BLOCK_SIZE, "1", NULL), PLUGINFS_OK);
    CHECK_EQ(pluginfs_write_begin_set(&fs, &member, 1, NULL, NULL), PLUGINFS_OK);
    fill_pattern(bytes, sizeof(bytes), 3);
    CHECK_EQ(write_whole(&fs, "y", "y.bin", bytes, sizeof(bytes), "1", NULL), PLUGINFS_OK);
    CHECK_EQ(pluginfs_remove(&fs, "x"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_defragment(&fs, NULL, NULL), PLUGINFS_OK);
    pluginfs_write_handle_t *h = NULL;
    CHECK_EQ(pluginfs_write_resume(&fs, "later", NULL, &h), PLUGINFS_OK);
    CHECK_EQ(stream_whole(&fs, h, bytes, sizeof(bytes)), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "later"), PLUGINFS_OK);
    CHECK_EQ(pluginfs_verify(&fs, "y"), PLUGINFS_OK);
    CHECK_EQ(mount_again(&m, &fs), PLUGINFS_OK);
    CHECK_EQ(fs.entry_count, 2u);
    pluginfs_mock_free(&m);
}

static int g_digests_left; /* the digest works this many times more, then has no memory */
static bool short_digest_final(uint8_t state[PLUGINFS_DIGEST_STATE_LEN], uint8_t out[PLUGINFS_SHA256_LEN]) {
    return pluginfs_mock_digest.final(state, out) && g_digests_left-- > 0;
}

/* Without a digest nothing is stored, moved or given up; once it works again all of it goes on. */
static void test_a_failing_digest_loses_nothing(void) {
    pluginfs_digest_ops_t digest = pluginfs_mock_digest;
    digest.final = short_digest_final;
    for (int works = 0; works < 10; works++) {
        pluginfs_mock_t m;
        pluginfs_t fs;
        uint8_t block[PLUGINFS_BLOCK_SIZE];
        fill_pattern(block, sizeof(block), 5);
        gap_before_moved_apps(&m, &fs);
        fs.digest = &digest;
        g_digests_left = works;
        (void)pluginfs_defragment(&fs, NULL, NULL);
        g_digests_left = 0;
        CHECK(write_whole(&fs, "new", "new.bin", block, sizeof(block), "1", NULL) != PLUGINFS_OK);
        CHECK_EQ(pluginfs_mount(&fs, &m.backend, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &digest), PLUGINFS_OK);
        CHECK_EQ(mount_again(&m, &fs), PLUGINFS_OK);
        CHECK(pluginfs_find(&fs, "new") == NULL);
        check_moved_apps(&fs, false);
        pluginfs_mock_free(&m);
    }
}

/* The marks are an aid only: with all of them erased, or every second one, the digest finds the same place. */
static void test_marks_that_do_not_read_back(uint32_t step, bool tear) {
    for (int32_t cut = 4;; cut++) {
        pluginfs_mock_t m;
        pluginfs_t fs;
        gap_before_moved_apps(&m, &fs);
        m.tear = tear;
        m.fail_after = (int32_t)m.op_count + cut;
        bool completed = pluginfs_defragment(&fs, NULL, NULL) == PLUGINFS_OK;
        m.fail_after = -1;
        uint8_t *marks = m.storage + (fs.table_active_page + 1u) * PLUGINFS_BLOCK_SIZE - PLUGINFS_MAX_BLOCKS;
        for (uint32_t block = 0; block < PLUGINFS_MAX_BLOCKS; block += step) {
            marks[block] = 0xFF;
        }
        CHECK_EQ(mount_again(&m, &fs), PLUGINFS_OK);
        check_moved_apps(&fs, true);
        pluginfs_mock_free(&m);
        if (completed) {
            break;
        }
    }
}

static int g_finals;
static bool wrong_for_a_while_final(uint8_t state[PLUGINFS_DIGEST_STATE_LEN], uint8_t out[PLUGINFS_SHA256_LEN]) {
    (void)pluginfs_mock_digest.final(state, out);
    g_finals++;
    out[0] ^= g_finals > (int)MOVED_APPS && g_finals <= (int)MOVED_APPS + 7; /* every split of the first app */
    return true;
}

/* An update whose compaction drops another row still replaces its own old copy, and only that. */
static void test_update_replaces_its_own_row_after_a_drop(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    static uint8_t bytes[PLUGINFS_BLOCK_SIZE * 3];
    pluginfs_digest_ops_t digest = pluginfs_mock_digest;
    digest.final = wrong_for_a_while_final;
    gap_before_moved_apps(&m, &fs);
    fs.digest = &digest;
    g_finals = 0;
    CHECK_EQ(write_whole(&fs, "end", "app.bin", bytes, sizeof(bytes), "2", NULL), PLUGINFS_OK);
    CHECK(pluginfs_find(&fs, "big") == NULL);
    CHECK(moved_app_intact(&fs, 1));
    CHECK_EQ(fs.entry_count, 2u);
    const struct plugstore_entry *updated = pluginfs_find(&fs, "end");
    CHECK(updated != NULL && strcmp(updated->version, "2") == 0);
    pluginfs_mock_free(&m);
}

/* A write that cannot be finished gives its blocks and its row back at once. */
static void test_refused_end_frees_its_space(void) {
    pluginfs_mock_t m;
    pluginfs_t fs;
    fresh(&m, &fs, TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    uint8_t data[PLUGINFS_BLOCK_SIZE], wrong[PLUGINFS_SHA256_LEN] = { 1 };
    fill_pattern(data, sizeof(data), 4);
    uint32_t free_before = pluginfs_free_blocks(&fs);
    for (uint32_t i = 0; i < PLUGINFS_MAX_ENTRIES + 2u; i++) {
        CHECK_EQ(write_whole(&fs, "p", "p.bin", data, sizeof(data), "1", wrong), PLUGINFS_ERR_CORRUPT);
    }
    CHECK_EQ(pluginfs_free_blocks(&fs), free_before);
    pluginfs_mock_free(&m);
}

int main(void) {
    test_install_contiguous_and_findable();
    test_reject_genuinely_full_even_after_defrag();
    test_reserve_not_used_by_normal_install_but_usable_by_defrag();
    test_defrag_not_triggered_when_first_fit_already_works();
    test_defrag_triggers_on_fragmentation();
    test_defrag_batched_exactly_two_table_writes();
    test_update_allocates_fresh_never_touches_old_until_swap();
    test_update_fails_cleanly_old_copy_intact();
    test_dirty_reclaim_on_mount();
    test_manifest_roundtrip_extended_fields();
    test_table_pingpong_recovery();
    test_defrag_recovery_partial_copies();
    test_chunk_size_independence();
    test_length_mismatch_rejected();
    test_checksum_mismatch_rejected();
    test_digest_abort_called_on_write_abort_and_short_write();
    test_write_abort_frees_immediately();
    test_write_begin_rejected_while_session_open();
    test_busy_rejects_other_mutating_calls();
    test_manifest_full_rejection();
    test_defensive_validation();
    test_table_sanity_quarantines_bad_entries();
    test_verify_pass_fail_and_manifest_corruption();
    test_trusted_default_roundtrip_and_verify_clears_it();
    test_trusted_survives_defrag_relocation();
    test_defrag_invariant_query_and_refusal();
    test_remove_frees_blocks();

    test_write_begin_set_reserves_every_member_before_any_streams();
    test_write_begin_set_all_or_nothing_on_partial_fit();
    test_write_begin_set_aggregate_shortage_refused_with_no_writes();
    test_write_begin_set_defrags_once_then_succeeds();
    test_write_begin_set_rejects_duplicate_or_already_occupied();
    test_write_resume_rejects_unreserved_id();
    test_halt_entry_hook_stops_defrag_from_relocating_mapped_entry();
    test_halt_entry_hook_allowing_everyone_matches_no_hook();
    test_halt_entry_hook_refuses_writers_of_a_pinned_id();

    sweep_torn_writes(TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, op_install, NULL, NULL, 0);
    sweep_torn_writes(TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, op_streaming_multi_chunk, NULL, NULL, 0);
    sweep_update_torn_writes(TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);
    sweep_defrag_torn_writes(TEST_TOTAL_BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT);

    test_refused_end_frees_its_space();
    test_a_failing_digest_loses_nothing();
    test_marks_that_do_not_read_back(1, false);
    test_marks_that_do_not_read_back(1, true);
    test_marks_that_do_not_read_back(2, true);
    test_update_replaces_its_own_row_after_a_drop();
    test_compaction_keeps_reserved_space();
    test_compaction_leaves_a_mismatched_app_in_place();
    test_mount_drops_only_the_unrecoverable_app();
    test_compaction_finishes_without_a_restart();
    sweep_compaction_cuts(false);
    sweep_compaction_cuts(true);

    printf("pluginfs: %d checks, %d torn-write-injection sweep points, %d failures\n",
           g_checks, g_torn_write_checks, g_failures);
    return g_failures ? 1 : 0;
}
