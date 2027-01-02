/* @req PLG-43
 *
 * The allocator behind include/pluginfs.h: block bookkeeping, the ping-pong table, the write session, compaction.
 *
 * Hazard: `table_commit()` alone changes `fs->entries`, `fs->entry_count` and the bitmap, and only after its flash
 * write has landed. A caller hands it a changed local copy and never edits `fs->entries` first, so a crash between two
 * commits leaves the store exactly at the first. The one exception is mount, which cleans the rows it has just loaded.
 */
#include "pluginfs.h"

#include <string.h>

/* ---- CRC32 (poly 0xEDB88320, the standard/zlib one), bit-by-bit - the
 * table is written a few hundred bytes at a time, on mount/write/defrag
 * only, so a lookup table isn't worth the code size. ---- */
#ifdef ESP_PLATFORM   /* on a chip: the mask ROM routine, the same value (panel/main/crc32_standard.h) */
#include "esp_rom_crc.h"
static uint32_t crc32_compute(const void *data, size_t length) {
    return esp_rom_crc32_le(0, (const uint8_t *)data, (uint32_t)length);
}
#else
static uint32_t crc32_compute(const void *data, size_t length) {
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t index = 0; index < length; index++) {
        crc ^= bytes[index];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}
#endif

struct table_header {
    uint32_t magic;
    uint32_t seq;
    uint32_t entry_count;
    uint32_t crc32;
};

static uint32_t reserve_blocks_of(const pluginfs_t *fs) {
    return (fs->data_block_count * fs->reserve_pct) / 100u;
}

static uint32_t blocks_needed(uint32_t length) {
    return (length + PLUGINFS_BLOCK_SIZE - 1u) / PLUGINFS_BLOCK_SIZE;
}

/* Blocks that are spoken for and must not be handed to a new allocation:
 * occupied entries, and also a dirty entry's blocks - it is mid-write (or
 * mid-relocation-copy) and nothing else may be placed there even though it
 * is not yet "occupied" in the public sense. */
static uint32_t occupied_blocks_total(const struct plugstore_entry *entries, uint32_t count) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < count; i++) {
        if ((entries[i].flags & PLUGINFS_FLAG_OCCUPIED) || entries[i].dirty) {
            total += entries[i].block_count;
        }
    }
    return total;
}

static bool ranges_overlap(uint32_t a_start, uint32_t a_count, uint32_t b_start, uint32_t b_count) {
    uint32_t a_end = a_start + a_count;
    uint32_t b_end = b_start + b_count;
    return a_start < b_end && b_start < a_end;
}

static void rebuild_bitmap(pluginfs_t *fs) {
    memset(fs->occ, 0, sizeof(fs->occ));
    for (uint32_t b = 0; b < fs->data_start_block && b < PLUGINFS_MAX_BLOCKS; b++) {
        fs->occ[b] = true; /* the table region is never allocatable */
    }
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        const struct plugstore_entry *e = &fs->entries[i];
        if (!(e->flags & PLUGINFS_FLAG_OCCUPIED) && !e->dirty) {
            continue; /* neither settled nor reserved-in-flight - nothing to mark */
        }
        for (uint32_t b = e->start_block; b < (uint32_t)e->start_block + e->block_count && b < PLUGINFS_MAX_BLOCKS; b++) {
            fs->occ[b] = true;
        }
    }
}

/* Writes `entries`/`count` as a new table version and, only on success,
 * adopts it into `fs` (entries array, entry_count, active page, seq, and a
 * rebuilt bitmap). On failure `fs` is left exactly as it was before the
 * call - the property the whole crash-safety story rests on. */
static pluginfs_err_t table_commit(pluginfs_t *fs, const struct plugstore_entry *entries, uint32_t count) {
    uint32_t target_page = fs->table_active_page ^ 1u;
    if (fs->dev->erase(fs->dev->ctx, target_page, 1) != 0) {
        return PLUGINFS_ERR_IO;
    }
    size_t entries_len = (size_t)count * sizeof(struct plugstore_entry);
    if (fs->dev->write(fs->dev->ctx, target_page, sizeof(struct table_header), entries, entries_len) != 0) {
        return PLUGINFS_ERR_IO;
    }
    struct table_header hdr;
    hdr.magic = PLUGINFS_TABLE_MAGIC;
    hdr.seq = fs->table_seq + 1u;
    hdr.entry_count = count;
    hdr.crc32 = crc32_compute(entries, entries_len);
    /* The header/CRC write is deliberately last: this page is not
     * readable-as-valid to a mount until this call lands. */
    if (fs->dev->write(fs->dev->ctx, target_page, 0, &hdr, sizeof(hdr)) != 0) {
        return PLUGINFS_ERR_IO;
    }
    fs->table_active_page = target_page;
    fs->table_seq = hdr.seq;
    memcpy(fs->entries, entries, entries_len);
    fs->entry_count = count;
    rebuild_bitmap(fs);
    return PLUGINFS_OK;
}

static bool read_table_page(const pluginfs_backend_t *dev, uint32_t page,
                             struct table_header *hdr_out, struct plugstore_entry *entries_out) {
    if (dev->read(dev->ctx, page, 0, hdr_out, sizeof(*hdr_out)) != 0) {
        return false;
    }
    if (hdr_out->magic != PLUGINFS_TABLE_MAGIC || hdr_out->entry_count > PLUGINFS_MAX_ENTRIES) {
        return false;
    }
    size_t entries_len = (size_t)hdr_out->entry_count * sizeof(struct plugstore_entry);
    if (dev->read(dev->ctx, page, sizeof(*hdr_out), entries_out, entries_len) != 0) {
        return false;
    }
    return crc32_compute(entries_out, entries_len) == hdr_out->crc32;
}

/* A compaction and verify work through this many bytes of stack at a time and take no heap, so any
 * task may call them and the size of a file does not matter. */
#define COPY_CHUNK 256u

static uint32_t chunk_of(uint32_t remaining, uint32_t most) {
    return remaining < most ? remaining : most;
}

/* The digest of a file whose first `moved` blocks lie at `new_start` and the others still at `start`. */
static pluginfs_err_t digest_blocks(const pluginfs_t *fs, const struct plugstore_entry *e, uint32_t moved,
                                    uint32_t new_start, uint8_t out[PLUGINFS_SHA256_LEN]) {
    uint8_t state[PLUGINFS_DIGEST_STATE_LEN];
    uint8_t chunk[COPY_CHUNK];
    bool read_ok = true;
    fs->digest->init(state);
    for (uint32_t offset = 0; read_ok && offset < e->length; offset += COPY_CHUNK) {
        uint32_t size = chunk_of(e->length - offset, COPY_CHUNK);
        uint32_t start = offset < moved * PLUGINFS_BLOCK_SIZE ? new_start : e->start_block;
        read_ok = fs->dev->read(fs->dev->ctx, start, offset, chunk, size) == 0;
        fs->digest->update(state, chunk, size);
    }
    return fs->digest->final(state, out) && read_ok ? PLUGINFS_OK : PLUGINFS_ERR_IO;
}

/* PLUGINFS_OK when the file, split as digest_blocks() says, is whole; PLUGINFS_ERR_CORRUPT when it is
 * not, and PLUGINFS_ERR_IO when that could not be found out. */
static pluginfs_err_t check_blocks(const pluginfs_t *fs, const struct plugstore_entry *e, uint32_t moved,
                                   uint32_t new_start) {
    uint8_t actual[PLUGINFS_SHA256_LEN];
    pluginfs_err_t err = digest_blocks(fs, e, moved, new_start, actual);
    if (err == PLUGINFS_OK && memcmp(actual, e->sha256, PLUGINFS_SHA256_LEN) != 0) {
        return PLUGINFS_ERR_CORRUPT;
    }
    return err;
}

/* Mount-time sanity gate: the CRC only proves the page was not randomly
 * corrupted, not that its content is internally consistent. Anything this
 * rejects is quarantined (dropped), never trusted. */
static bool entry_should_keep(const struct plugstore_entry *e, uint32_t data_start, uint32_t total_blocks) {
    if (e->dirty) {
        return false; /* an interrupted write session - see the file header */
    }
    if (!(e->flags & PLUGINFS_FLAG_OCCUPIED)) {
        return false; /* not a valid steady-state entry shape */
    }
    if (e->block_count == 0) {
        return false;
    }
    if (e->start_block < data_start) {
        return false;
    }
    if ((uint32_t)e->start_block + e->block_count > total_blocks) {
        return false;
    }
    return true;
}

/* ---- Batched defrag, see include/pluginfs.h: defrag_once() plans, finish_relocation() copies and finalizes. ---- */

/* Fills `order` with the index of every entry, ascending by `start_block`: the order a compaction
 * plans and copies in. */
static void sort_by_start(const struct plugstore_entry *entries, uint32_t count, uint8_t *order) {
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = i;
        for (; at > 0 && entries[order[at - 1]].start_block > entries[i].start_block; at--) {
            order[at] = order[at - 1];
        }
        order[at] = (uint8_t)i;
    }
}

static bool pinned(const pluginfs_t *fs, const char *plugin_id) {
    return fs->halt_entry_fn != NULL && !fs->halt_entry_fn(fs->halt_entry_ctx, plugin_id);
}

/* @req PLG-47
 * Packs the entries toward the front in ascending start_block order. One that may not move is an obstacle: `cursor`
 * jumps past its end and the later ones pack behind it. Spans do not overlap and `cursor` never passes the start of the
 * entry it reaches, so a planned place is always lower than the old one and free of every entry not moved yet. */
static void compute_defrag_plan(pluginfs_t *fs, uint32_t whole, struct plugstore_entry *proposed, bool *any_move) {
    uint8_t order[PLUGINFS_MAX_ENTRIES];
    sort_by_start(proposed, fs->entry_count, order);
    uint32_t cursor = fs->data_start_block;
    *any_move = false;
    for (uint32_t k = 0; k < fs->entry_count; k++) {
        uint32_t idx = order[k];
        struct plugstore_entry *e = &proposed[idx];
        uint32_t original_start = e->start_block;

        if (cursor == original_start) {
            /* Already exactly where compaction would put it - nothing to
             * decide and nothing to ask a halt hook about; PLG-47's hook
             * exists to gate an actual relocation, not every entry. */
            cursor += e->block_count;
            continue;
        }

        bool can_move = (whole & (1u << idx)) != 0 && !pinned(fs, e->plugin_id);
        if (!can_move) {
            uint32_t obstacle_end = original_start + e->block_count;
            if (obstacle_end > cursor) {
                cursor = obstacle_end;
            }
            continue;
        }

        e->new_start_block = (uint16_t)cursor;
        e->flags |= PLUGINFS_FLAG_PENDING_RELOCATION;
        *any_move = true;
        cursor += e->block_count;
    }
}

/* The end of a table page holds one byte per block of the partition, erased with the page and outside its
 * CRC: 0 once the file block that starts there has been copied to its planned place. */
#define COPIED_MARKS (PLUGINFS_BLOCK_SIZE - PLUGINFS_MAX_BLOCKS)
_Static_assert(sizeof(struct table_header) + PLUGINFS_MAX_ENTRIES * sizeof(struct plugstore_entry) <= COPIED_MARKS,
               "the copied marks overlap the table");

/* How many blocks of a planned move are already at the new place. PLUGINFS_ERR_CORRUPT: the file is at
 * neither place, nor split between them. */
static pluginfs_err_t find_moved_blocks(const pluginfs_t *fs, const struct plugstore_entry *e, uint32_t *out_moved) {
    uint32_t count = blocks_needed(e->length);
    uint32_t moved = 0;
    for (; moved < count; moved++) {
        uint8_t mark;
        if (fs->dev->read(fs->dev->ctx, fs->table_active_page, COPIED_MARKS + e->start_block + moved, &mark, 1) != 0) {
            return PLUGINFS_ERR_IO;
        }
        if (mark != 0) {
            break;
        }
    }
    *out_moved = moved;
    pluginfs_err_t err = check_blocks(fs, e, moved, e->new_start_block);
    /* Without marks, or with one that does not read back, the digest tells the split. */
    for (uint32_t split = count + 1u; err == PLUGINFS_ERR_CORRUPT && split-- > 0;) {
        *out_moved = split;
        err = check_blocks(fs, e, split, e->new_start_block);
    }
    return err;
}

/* Each block is erased just before it is written, and marked right after: the new place is always lower,
 * so a block's old place is not written before the block itself is copied, also where the two overlap. */
static pluginfs_err_t copy_blocks(const pluginfs_t *fs, const struct plugstore_entry *e, uint32_t moved) {
    static const uint8_t COPIED = 0;
    const pluginfs_backend_t *dev = fs->dev;
    uint8_t chunk[COPY_CHUNK];
    for (uint32_t offset = moved * PLUGINFS_BLOCK_SIZE; offset < e->length;) {
        uint32_t block = offset / PLUGINFS_BLOCK_SIZE;
        uint32_t size = chunk_of(e->length - offset, COPY_CHUNK);
        if ((offset % PLUGINFS_BLOCK_SIZE == 0 && dev->erase(dev->ctx, e->new_start_block + block, 1) != 0) ||
            dev->read(dev->ctx, e->start_block, offset, chunk, size) != 0 ||
            dev->write(dev->ctx, e->new_start_block, offset, chunk, size) != 0) {
            return PLUGINFS_ERR_IO;
        }
        offset += size;
        if ((offset % PLUGINFS_BLOCK_SIZE == 0 || offset == e->length) &&
            dev->write(dev->ctx, fs->table_active_page, COPIED_MARKS + e->start_block + block, &COPIED, 1) != 0) {
            return PLUGINFS_ERR_IO;
        }
    }
    return PLUGINFS_OK;
}

/* Step e: the second and last table write of a defrag pass. A row in `lost` is dropped. */
static __attribute__((noinline)) pluginfs_err_t defrag_finalize(pluginfs_t *fs, uint32_t lost) {
    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    uint32_t count = 0;
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        if (lost & (1u << i)) {
            continue;
        }
        struct plugstore_entry *e = &proposed[count++];
        *e = fs->entries[i];
        if (e->flags & PLUGINFS_FLAG_PENDING_RELOCATION) {
            e->start_block = e->new_start_block;
            e->flags &= ~PLUGINFS_FLAG_PENDING_RELOCATION;
            e->new_start_block = 0;
        }
    }
    return table_commit(fs, proposed, count);
}

/* Steps d and e for whatever is still planned, from wherever it stopped; a fresh plan is the case where
 * nothing is moved yet. A file whose bytes are at neither place is given up alone: keeping it would hold
 * up every later change of the store. On a flash or digest failure the plan stays, for the next try.
 * `changed`: the rows in RAM are to be stored even when nothing is planned. */
static pluginfs_err_t finish_relocation(pluginfs_t *fs, bool changed) {
    uint8_t order[PLUGINFS_MAX_ENTRIES];
    sort_by_start(fs->entries, fs->entry_count, order);
    uint32_t lost = 0;
    for (uint32_t k = 0; k < fs->entry_count; k++) {
        const struct plugstore_entry *e = &fs->entries[order[k]];
        if (!(e->flags & PLUGINFS_FLAG_PENDING_RELOCATION)) {
            continue;
        }
        changed = true;
        uint32_t moved;
        pluginfs_err_t err = find_moved_blocks(fs, e, &moved);
        if (err == PLUGINFS_ERR_CORRUPT) {
            lost |= 1u << order[k];
            continue;
        }
        if (err == PLUGINFS_OK) {
            err = copy_blocks(fs, e, moved);
        }
        if (err != PLUGINFS_OK) {
            return err;
        }
    }
    return changed ? defrag_finalize(fs, lost) : PLUGINFS_OK;
}

/* The gate of every call that changes the store: no session open, and no half-done compaction left,
 * whose planned places the occupancy bitmap does not show. */
static pluginfs_err_t ready_to_change(pluginfs_t *fs) {
    return fs->busy ? PLUGINFS_ERR_BUSY : finish_relocation(fs, false);
}

pluginfs_err_t pluginfs_format(const pluginfs_backend_t *dev, uint32_t total_blocks) {
    if (dev == NULL || total_blocks <= PLUGINFS_TABLE_PAGES) {
        return PLUGINFS_ERR_INVALID;
    }
    if (dev->erase(dev->ctx, 0, PLUGINFS_TABLE_PAGES) != 0) {
        return PLUGINFS_ERR_IO;
    }
    struct table_header hdr = { PLUGINFS_TABLE_MAGIC, 1u, 0u, crc32_compute(NULL, 0) };
    if (dev->write(dev->ctx, 0, 0, &hdr, sizeof(hdr)) != 0) {
        return PLUGINFS_ERR_IO;
    }
    return PLUGINFS_OK;
}

/* Reads the valid table page with the higher seq into `fs`; false when neither page is valid. */
static bool load_table(pluginfs_t *fs) {
    struct table_header hdr[PLUGINFS_TABLE_PAGES];
    bool valid[PLUGINFS_TABLE_PAGES];
    uint32_t page = 0;
    for (uint32_t p = 0; p < PLUGINFS_TABLE_PAGES; p++) {
        valid[p] = read_table_page(fs->dev, p, &hdr[p], fs->entries);
        page = valid[p] && (!valid[page] || hdr[p].seq > hdr[page].seq) ? p : page;
    }
    if (!valid[page] || !read_table_page(fs->dev, page, &hdr[page], fs->entries)) {
        return false;
    }
    fs->table_active_page = page;
    fs->table_seq = hdr[page].seq;
    fs->entry_count = hdr[page].entry_count;
    return true;
}

/* The mount-time sanity + reclaim pass (see include/pluginfs.h, "The table
 * region"): drops any dirty entry, any entry failing the bounds/zero-count
 * check, and both sides of an overlapping pair; neutralizes an implausible
 * pending-relocation target on an otherwise-valid entry. Works on the loaded
 * rows in place; true when they changed. */
static bool reclaim_entries(pluginfs_t *fs) {
    struct plugstore_entry *rows = fs->entries;
    uint32_t count = fs->entry_count;
    bool keep[PLUGINFS_MAX_ENTRIES];
    for (uint32_t i = 0; i < count; i++) {
        keep[i] = entry_should_keep(&rows[i], fs->data_start_block, fs->total_blocks);
        for (uint32_t j = 0; j < i; j++) {
            if (keep[i] && keep[j] && ranges_overlap(rows[i].start_block, rows[i].block_count, rows[j].start_block, rows[j].block_count)) {
                keep[i] = false;
                keep[j] = false;
            }
        }
    }

    bool changed = false;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (!keep[i]) {
            changed = true; /* dropped: dirty, or failed a sanity check */
            continue;
        }
        struct plugstore_entry *e = &rows[kept++];
        memmove(e, &rows[i], sizeof(*e));
        if ((e->flags & PLUGINFS_FLAG_PENDING_RELOCATION) &&
            (e->new_start_block < fs->data_start_block || e->new_start_block > e->start_block)) {
            /* An implausible relocation target (a plan only ever moves a file down) - neutralize just the
             * plan for this one entry. start_block (already validated above) stays authoritative. */
            e->flags &= ~PLUGINFS_FLAG_PENDING_RELOCATION;
            e->new_start_block = 0;
            changed = true;
        }
    }
    fs->entry_count = kept;
    rebuild_bitmap(fs);
    return changed;
}

/* "Call halt if given, else fall back to the documented stub." See
 * include/pluginfs.h's file header, precondition 2 - this is PluginFS's own
 * convenience seam, not the authoritative running-instance check. */
static void halt_instances(pluginfs_halt_instances_fn halt, void *halt_ctx) {
    if (halt != NULL) {
        halt(halt_ctx);
    } else {
        pluginfs_halt_running_instances_stub(halt_ctx);
    }
}

pluginfs_err_t pluginfs_mount(pluginfs_t *fs, const pluginfs_backend_t *dev,
                               uint32_t total_blocks, uint32_t reserve_pct,
                               const pluginfs_digest_ops_t *digest) {
    if (fs == NULL || dev == NULL || digest == NULL ||
        digest->init == NULL || digest->update == NULL || digest->final == NULL ||
        total_blocks <= PLUGINFS_TABLE_PAGES || total_blocks > PLUGINFS_MAX_BLOCKS ||
        reserve_pct >= 100u) {
        return PLUGINFS_ERR_INVALID;
    }
    memset(fs, 0, sizeof(*fs));
    fs->dev = dev;
    fs->digest = digest;
    fs->total_blocks = total_blocks;
    fs->data_start_block = PLUGINFS_TABLE_PAGES;
    fs->data_block_count = total_blocks - PLUGINFS_TABLE_PAGES;
    fs->reserve_pct = reserve_pct;

    if (!load_table(fs)) {
        return PLUGINFS_ERR_TABLE_CORRUPT;
    }
    /* One commit for both, after the moves: a table write in between would drop the copied marks. A failure
     * leaves the plan for the next change or the next mount; the other files are usable meanwhile. */
    (void)finish_relocation(fs, reclaim_entries(fs));
    return PLUGINFS_OK;
}

/* @req PLG-47 */
void pluginfs_set_halt_entry_hook(pluginfs_t *fs, pluginfs_halt_entry_fn fn, void *ctx) {
    if (fs == NULL) {
        return;
    }
    fs->halt_entry_fn = fn;
    fs->halt_entry_ctx = ctx;
}

static int find_index(const pluginfs_t *fs, const char *plugin_id) {
    if (plugin_id == NULL) {
        return -1;
    }
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        /* A planned move that could not finish has its bytes in two places: not there until it has. */
        if ((fs->entries[i].flags & (PLUGINFS_FLAG_OCCUPIED | PLUGINFS_FLAG_PENDING_RELOCATION)) == PLUGINFS_FLAG_OCCUPIED &&
            strncmp(fs->entries[i].plugin_id, plugin_id, PLUGINFS_PLUGIN_ID_LEN) == 0) {
            return (int)i;
        }
    }
    return -1;
}

const struct plugstore_entry *pluginfs_find(const pluginfs_t *fs, const char *plugin_id) {
    if (fs == NULL) {
        return NULL;
    }
    int idx = find_index(fs, plugin_id);
    return idx >= 0 ? &fs->entries[idx] : NULL;
}

/* find_index()'s counterpart for a reservation still in flight - @req
 * PLG-47. Matches `dirty`, not PLUGINFS_FLAG_OCCUPIED; a plugin_id can only
 * ever have one or the other at a time (an update's dirty entry and its old
 * occupied entry share no plugin_id match here since the old one keeps its
 * own slot until write_end()'s single commit retires it - find_index()
 * already only sees the occupied side of that pair). */
static int find_dirty_index(const pluginfs_t *fs, const char *plugin_id) {
    if (plugin_id == NULL) {
        return -1;
    }
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        if (fs->entries[i].dirty &&
            strncmp(fs->entries[i].plugin_id, plugin_id, PLUGINFS_PLUGIN_ID_LEN) == 0) {
            return (int)i;
        }
    }
    return -1;
}

const struct plugstore_entry *pluginfs_find_reserved(const pluginfs_t *fs, const char *plugin_id) {
    if (fs == NULL) {
        return NULL;
    }
    int idx = find_dirty_index(fs, plugin_id);
    return idx >= 0 ? &fs->entries[idx] : NULL;
}

/* First-fit scan of the occupancy bitmap for `need` contiguous free blocks,
 * within [data_start_block, region_end). Returns false if none exists. */
/* The scan itself, against any occupancy array - not necessarily fs->occ.
 * @req PLG-47's pluginfs_write_begin_set() reuses this against a scratch
 * copy while staging a whole batch, without touching fs at all; find_free_run()
 * below is this same scan against the real, live fs->occ. */
static bool find_free_run_in(const bool *occ, uint32_t data_start_block, uint32_t need,
                              uint32_t region_end, uint32_t *out_start) {
    uint32_t run_start = 0, run_len = 0;
    for (uint32_t b = data_start_block; b < region_end; b++) {
        if (!occ[b]) {
            if (run_len == 0) {
                run_start = b;
            }
            run_len++;
            if (run_len >= need) {
                *out_start = run_start;
                return true;
            }
        } else {
            run_len = 0;
        }
    }
    return false;
}

static bool find_free_run(const pluginfs_t *fs, uint32_t need, uint32_t region_end, uint32_t *out_start) {
    return find_free_run_in(fs->occ, fs->data_start_block, need, region_end, out_start);
}

uint32_t pluginfs_free_blocks(const pluginfs_t *fs) {
    uint32_t usable = fs->data_block_count - reserve_blocks_of(fs);
    uint32_t occupied = occupied_blocks_total(fs->entries, fs->entry_count);
    return usable > occupied ? usable - occupied : 0;
}

uint32_t pluginfs_largest_entry_blocks(const pluginfs_t *fs) {
    uint32_t max = 0;
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        if ((fs->entries[i].flags & PLUGINFS_FLAG_OCCUPIED) && fs->entries[i].block_count > max) {
            max = fs->entries[i].block_count;
        }
    }
    return max;
}

bool pluginfs_check_defrag_invariant(const pluginfs_t *fs) {
    uint32_t occupied = occupied_blocks_total(fs->entries, fs->entry_count);
    uint32_t total_free = fs->data_block_count > occupied ? fs->data_block_count - occupied : 0;
    return total_free >= pluginfs_largest_entry_blocks(fs);
}

void pluginfs_halt_running_instances_stub(void *ctx) {
    (void)ctx;
    /* Deliberately a no-op. See include/pluginfs.h's file header: no real
     * "halt every running plugin instance" hook exists anywhere in this
     * tree yet (plug.c searched). This stub exists so a
     * caller who does not pass a real halt function gets an obviously-named
     * no-op instead of pluginfs.c silently pretending one was called. */
}

static bool valid_string_field(const char *s, size_t max_len) {
    if (s == NULL) {
        return false;
    }
    /* strnlen, not strlen: bounded against untrusted (possibly not
     * NUL-terminated within max_len) input. A NUL must exist strictly
     * before max_len, leaving room for the copy below to NUL-terminate. */
    return strnlen(s, max_len) < max_len;
}

/* Steps a to c. Its own frame, so its copy of the table is off the stack before the copies start. */
static __attribute__((noinline)) pluginfs_err_t commit_defrag_plan(pluginfs_t *fs, uint32_t whole) {
    bool any_move = false;
    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    memcpy(proposed, fs->entries, (size_t)fs->entry_count * sizeof(struct plugstore_entry));
    compute_defrag_plan(fs, whole, proposed, &any_move);
    return any_move ? table_commit(fs, proposed, fs->entry_count) : PLUGINFS_OK; /* already packed: no table write */
}

/* One real defrag attempt: halt, check the invariant, and - only if the
 * plan actually needs to move something - commit the plan, execute the
 * copies, and finalize. This is the fragmentation-caused branch alloc_run()
 * always had inline; pulled out so @req PLG-47's pluginfs_write_begin_set()
 * can run the identical sequence once for a whole batch instead of
 * restating it. Returns PLUGINFS_ERR_NOSPACE if the invariant does not
 * hold (no destination could ever exist for whichever file needs to move);
 * PLUGINFS_OK on a completed pass, including one that moved nothing because
 * nothing was fragmented; otherwise whatever the commit/copy/finalize
 * sequence itself failed with. Assumes fs->busy is already held. */
static pluginfs_err_t defrag_once(pluginfs_t *fs, pluginfs_halt_instances_fn halt, void *halt_ctx) {
    halt_instances(halt, halt_ctx);
    if (!pluginfs_check_defrag_invariant(fs)) {
        return PLUGINFS_ERR_NOSPACE;
    }
    /* Space reserved for an app still to come stays where it is, and so does an app whose bytes do not
     * match its digest: an interrupted move of it could not be told from a finished one. */
    uint32_t whole = 0;
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        if (!fs->entries[i].dirty && check_blocks(fs, &fs->entries[i], 0, 0) == PLUGINFS_OK) {
            whole |= 1u << i;
        }
    }
    pluginfs_err_t err = commit_defrag_plan(fs, whole);
    if (err != PLUGINFS_OK) {
        return err;
    }
    return finish_relocation(fs, false);
}

/* Tries to place `need` blocks; on a fragmentation-caused failure, defrags
 * once (defrag_once()) and retries exactly once. Does not attempt a defrag
 * at all when the aggregate free space (excluding the reserve) is already
 * less than `need` - that is a genuine out-of-space refusal, not
 * fragmentation. Assumes fs->busy is already held by the caller (this
 * never itself takes/releases it). */
static pluginfs_err_t alloc_run(pluginfs_t *fs, uint32_t need, pluginfs_halt_instances_fn halt, void *halt_ctx, uint32_t *out_start) {
    uint32_t usable_total = fs->data_block_count - reserve_blocks_of(fs);
    uint32_t occupied = occupied_blocks_total(fs->entries, fs->entry_count);
    if (occupied > usable_total || need > usable_total - occupied) {
        return PLUGINFS_ERR_NOSPACE; /* genuinely out of space - no defrag attempted */
    }
    uint32_t region_end = fs->data_start_block + usable_total;
    if (find_free_run(fs, need, region_end, out_start)) {
        return PLUGINFS_OK;
    }
    /* Enough aggregate space, but no single contiguous run - fragmentation. */
    pluginfs_err_t err = defrag_once(fs, halt, halt_ctx);
    if (err != PLUGINFS_OK) {
        return err;
    }
    if (find_free_run(fs, need, region_end, out_start)) {
        return PLUGINFS_OK;
    }
    return PLUGINFS_ERR_NOSPACE; /* fragmentation persisted past a full defrag pass */
}

/* The "could this size ever fit, regardless of what else is on the
 * partition" short-circuit pluginfs_write_begin() and (@req PLG-47)
 * pluginfs_write_begin_set() both need before attempting anything real -
 * shared so the arithmetic is stated once. */
static bool could_ever_fit(const pluginfs_t *fs, uint32_t total_length) {
    uint32_t usable_total = fs->data_block_count - reserve_blocks_of(fs);
    return (uint64_t)total_length <= (uint64_t)usable_total * PLUGINFS_BLOCK_SIZE;
}

/* Commits a fresh dirty entry for (plugin_id/filename/total_length/version)
 * at an already-chosen `start`/`need` - the "make a manifest row" half of
 * opening a write session, shared by pluginfs_write_begin() and
 * pluginfs_write_begin_set() (@req PLG-47): the only difference between an
 * ordinary install and one set member's reservation is who chose `start`
 * and what happens after this commit, not how the row itself is built. */
static __attribute__((noinline)) pluginfs_err_t commit_dirty_entry(pluginfs_t *fs, const char *plugin_id, const char *filename,
                                          uint32_t total_length, const char *version,
                                          uint32_t start, uint32_t need, uint32_t *out_idx) {
    if (fs->entry_count >= PLUGINFS_MAX_ENTRIES) {
        return PLUGINFS_ERR_NOMEM; /* belt-and-braces: every caller already checks this against its own batch size first */
    }
    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    memcpy(proposed, fs->entries, (size_t)fs->entry_count * sizeof(struct plugstore_entry));
    uint32_t idx = fs->entry_count;
    struct plugstore_entry tmpl;
    memset(&tmpl, 0, sizeof(tmpl));
    strncpy(tmpl.plugin_id, plugin_id, PLUGINFS_PLUGIN_ID_LEN - 1);
    strncpy(tmpl.filename, filename, PLUGINFS_FILENAME_LEN - 1);
    strncpy(tmpl.version, version, PLUGINFS_VERSION_LEN - 1);
    tmpl.length = total_length;
    tmpl.start_block = (uint16_t)start;
    tmpl.block_count = (uint16_t)need;
    tmpl.dirty = 1;
    tmpl.flags = 0; /* not occupied yet; trusted defaults false */
    proposed[idx] = tmpl;
    pluginfs_err_t err = table_commit(fs, proposed, fs->entry_count + 1);
    if (err == PLUGINFS_OK) {
        *out_idx = idx;
    }
    return err;
}

/* Populates fs->session from an already-committed dirty entry and hands it
 * back - the "open a streaming session" half, shared by the tail of
 * pluginfs_write_begin() (old_idx may be a real retiring entry) and all of
 * pluginfs_write_resume() (@req PLG-47: old_idx is always -1, a set member
 * is always a fresh install - see pluginfs_write_begin_set()). */
static void bind_session(pluginfs_t *fs, int old_idx, uint32_t new_idx, uint32_t start, uint32_t block_count,
                          uint32_t total_length, const uint8_t expected_sha256[PLUGINFS_SHA256_LEN],
                          pluginfs_write_handle_t **out_handle) {
    pluginfs_write_handle_t *h = &fs->session;
    memset(h, 0, sizeof(*h));
    h->old_idx = old_idx;
    h->new_idx = new_idx;
    h->start_block = start;
    h->block_count = block_count;
    h->total_length = total_length;
    h->written = 0;
    h->next_erase_block = start; /* nothing erased yet - erase is lazy */
    if (expected_sha256 != NULL) {
        h->has_expected = true;
        memcpy(h->expected_sha256, expected_sha256, PLUGINFS_SHA256_LEN);
    }
    fs->digest->init(h->digest_state);
    *out_handle = h;
}

pluginfs_err_t pluginfs_write_begin(pluginfs_t *fs, const char *plugin_id, const char *filename,
                                     uint32_t total_length, const char *version,
                                     const uint8_t expected_sha256[PLUGINFS_SHA256_LEN],
                                     pluginfs_halt_instances_fn halt, void *halt_ctx,
                                     pluginfs_write_handle_t **out_handle) {
    if (fs == NULL || out_handle == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    pluginfs_err_t err = ready_to_change(fs);
    if (err != PLUGINFS_OK) {
        return err;
    }
    if (!valid_string_field(plugin_id, PLUGINFS_PLUGIN_ID_LEN) ||
        !valid_string_field(filename, PLUGINFS_FILENAME_LEN) ||
        !valid_string_field(version, PLUGINFS_VERSION_LEN)) {
        return PLUGINFS_ERR_INVALID;
    }
    if (total_length == 0) {
        return PLUGINFS_ERR_INVALID;
    }
    if (!could_ever_fit(fs, total_length)) {
        return PLUGINFS_ERR_NOSPACE; /* could never fit, no point trying */
    }
    if (fs->entry_count >= PLUGINFS_MAX_ENTRIES) {
        return PLUGINFS_ERR_NOMEM;
    }
    if (pinned(fs, plugin_id)) {
        return PLUGINFS_ERR_PINNED;
    }

    fs->busy = true;
    uint32_t need = blocks_needed(total_length);
    uint32_t start;
    err = alloc_run(fs, need, halt, halt_ctx, &start);
    if (err != PLUGINFS_OK) {
        fs->busy = false;
        return err;
    }

    int old_idx = find_index(fs, plugin_id); /* only now: a compaction may have changed the rows */
    uint32_t idx;
    err = commit_dirty_entry(fs, plugin_id, filename, total_length, version, start, need, &idx); /* commit 1 */
    if (err != PLUGINFS_OK) {
        fs->busy = false;
        return err;
    }

    bind_session(fs, old_idx, idx, start, need, total_length, expected_sha256, out_handle);
    return PLUGINFS_OK; /* fs->busy stays held for the whole session */
}

/* Tries a first-fit placement for every member of `members[0..n)` against a
 * scratch copy of fs->occ - no defrag, no flash I/O, and fs itself is never
 * touched. On success, fills entries_out[0..n) with a full dirty manifest
 * entry for each member, at the position staged for it, in the same order
 * as `members`. Returns false the moment any member does not fit in
 * whatever the scratch copy has left - the caller's job (@req PLG-47:
 * pluginfs_write_begin_set()) is to defrag the real fs for real and retry
 * this once, the same one-retry discipline alloc_run() already uses for a
 * single item. */
static bool stage_batch(const pluginfs_t *fs, const pluginfs_set_member_t *members, size_t n,
                         struct plugstore_entry entries_out[]) {
    bool occ[PLUGINFS_MAX_BLOCKS];
    memcpy(occ, fs->occ, sizeof(occ));
    uint32_t usable_total = fs->data_block_count - reserve_blocks_of(fs);
    uint32_t region_end = fs->data_start_block + usable_total;

    for (size_t i = 0; i < n; i++) {
        uint32_t need = blocks_needed(members[i].total_length);
        uint32_t start;
        if (!find_free_run_in(occ, fs->data_start_block, need, region_end, &start)) {
            return false;
        }
        for (uint32_t b = start; b < start + need; b++) {
            occ[b] = true;
        }
        struct plugstore_entry tmpl;
        memset(&tmpl, 0, sizeof(tmpl));
        strncpy(tmpl.plugin_id, members[i].plugin_id, PLUGINFS_PLUGIN_ID_LEN - 1);
        strncpy(tmpl.filename, members[i].filename, PLUGINFS_FILENAME_LEN - 1);
        strncpy(tmpl.version, members[i].version, PLUGINFS_VERSION_LEN - 1);
        tmpl.length = members[i].total_length;
        tmpl.start_block = (uint16_t)start;
        tmpl.block_count = (uint16_t)need;
        tmpl.dirty = 1;
        entries_out[i] = tmpl;
    }
    return true;
}

/* The per-member validation pass pluginfs_write_begin_set() needs before
 * touching fs->busy or anything real - field shape, "could this member ever
 * fit" (could_ever_fit()), "is it already occupied", "is it named twice in
 * this same set" - plus the running `*out_total_need` the aggregate
 * short-circuit right after this call needs. Pulled into its own function
 * because this loop, not the staging/defrag/commit sequence after it, is
 * where most of pluginfs_write_begin_set()'s own branching lived
 * (complexcheck.py's CCN gate). */
static pluginfs_err_t validate_set_members(const pluginfs_t *fs, const pluginfs_set_member_t *members, size_t n,
                                            uint32_t *out_total_need) {
    uint32_t total_need = 0;
    for (size_t i = 0; i < n; i++) {
        if (!valid_string_field(members[i].plugin_id, PLUGINFS_PLUGIN_ID_LEN) ||
            !valid_string_field(members[i].filename, PLUGINFS_FILENAME_LEN) ||
            !valid_string_field(members[i].version, PLUGINFS_VERSION_LEN) ||
            members[i].total_length == 0) {
            return PLUGINFS_ERR_INVALID;
        }
        if (!could_ever_fit(fs, members[i].total_length)) {
            return PLUGINFS_ERR_NOSPACE; /* this one member alone could never fit, no point trying */
        }
        /* Every member is a fresh install - see pluginfs.h's own comment on
         * why a set is scoped that way. Rejecting an already-occupied or
         * duplicated id here, before fs->busy is even taken, keeps this
         * check symmetric with every other precondition write_begin() also
         * checks before committing anything. */
        if (find_index(fs, members[i].plugin_id) >= 0) {
            return PLUGINFS_ERR_INVALID;
        }
        if (pinned(fs, members[i].plugin_id)) {
            return PLUGINFS_ERR_PINNED;
        }
        for (size_t j = 0; j < i; j++) {
            if (strncmp(members[i].plugin_id, members[j].plugin_id, PLUGINFS_PLUGIN_ID_LEN) == 0) {
                return PLUGINFS_ERR_INVALID; /* the same id named twice in one set */
            }
        }
        total_need += blocks_needed(members[i].total_length);
    }
    *out_total_need = total_need;
    return PLUGINFS_OK;
}

/* @req PLG-47 - see pluginfs.h's own comment on this call.
 *
 * Stages the whole batch in memory first (stage_batch(), against a scratch
 * occupancy copy - no flash I/O), defragments for real at most once if
 * staging did not fit the first time, then commits every member's
 * reservation in exactly **one** table write: a successful set costs one
 * flash-page erase+write cycle regardless of how many members it has,
 * matching the batched-defrag discipline pluginfs.h's own file header
 * already describes for compute_defrag_plan() ("two table writes,
 * regardless of file count"), and a rejected set costs zero - there is
 * nothing to roll back, because nothing was ever committed. */
pluginfs_err_t pluginfs_write_begin_set(pluginfs_t *fs, const pluginfs_set_member_t *members, size_t n,
                                         pluginfs_halt_instances_fn halt, void *halt_ctx) {
    if (fs == NULL || members == NULL || n == 0 || n > PLUGINFS_MAX_ENTRIES) {
        return PLUGINFS_ERR_INVALID;
    }
    pluginfs_err_t err = ready_to_change(fs);
    if (err != PLUGINFS_OK) {
        return err;
    }
    uint32_t total_need;
    err = validate_set_members(fs, members, n, &total_need);
    if (err != PLUGINFS_OK) {
        return err;
    }
    if (fs->entry_count + n > PLUGINFS_MAX_ENTRIES) {
        return PLUGINFS_ERR_NOMEM;
    }

    fs->busy = true;

    /* The aggregate short-circuit alloc_run() also takes for a single item:
     * refuse before ever attempting a defrag if the combined need is more
     * than this partition could ever hold free, fragmentation aside. */
    uint32_t usable_total = fs->data_block_count - reserve_blocks_of(fs);
    uint32_t occupied = occupied_blocks_total(fs->entries, fs->entry_count);
    if (occupied > usable_total || total_need > usable_total - occupied) {
        fs->busy = false;
        return PLUGINFS_ERR_NOSPACE;
    }

    struct plugstore_entry staged[PLUGINFS_MAX_ENTRIES];
    if (!stage_batch(fs, members, n, staged)) {
        /* Enough aggregate space, but not as one first-fit pass each - the
         * same fragmentation shape alloc_run() answers with one defrag
         * attempt and one retry, generalized to the whole batch at once. */
        err = defrag_once(fs, halt, halt_ctx);
        if (err != PLUGINFS_OK) {
            fs->busy = false;
            return err;
        }
        if (!stage_batch(fs, members, n, staged)) {
            fs->busy = false;
            return PLUGINFS_ERR_NOSPACE; /* fragmentation persisted past a full defrag pass */
        }
    }

    struct plugstore_entry final_entries[PLUGINFS_MAX_ENTRIES];
    memcpy(final_entries, fs->entries, (size_t)fs->entry_count * sizeof(struct plugstore_entry));
    memcpy(final_entries + fs->entry_count, staged, n * sizeof(struct plugstore_entry));
    err = table_commit(fs, final_entries, fs->entry_count + (uint32_t)n); /* the one commit */
    fs->busy = false;
    return err;
}

pluginfs_err_t pluginfs_write_resume(pluginfs_t *fs, const char *plugin_id,
                                      const uint8_t expected_sha256[PLUGINFS_SHA256_LEN],
                                      pluginfs_write_handle_t **out_handle) {
    if (fs == NULL || out_handle == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    pluginfs_err_t err = ready_to_change(fs);
    if (err != PLUGINFS_OK) {
        return err;
    }
    int idx = find_dirty_index(fs, plugin_id);
    if (idx < 0) {
        return PLUGINFS_ERR_NOTFOUND;
    }
    if (pinned(fs, plugin_id)) {
        return PLUGINFS_ERR_PINNED;
    }
    fs->busy = true;
    const struct plugstore_entry *e = &fs->entries[idx];
    bind_session(fs, -1, (uint32_t)idx, e->start_block, e->block_count, e->length, expected_sha256, out_handle);
    return PLUGINFS_OK;
}

pluginfs_err_t pluginfs_write_chunk(pluginfs_t *fs, pluginfs_write_handle_t *handle, const void *buf, uint32_t len) {
    if (fs == NULL || handle != &fs->session || !fs->busy) {
        return PLUGINFS_ERR_INVALID;
    }
    if (len == 0) {
        return PLUGINFS_OK;
    }
    if (buf == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    pluginfs_write_handle_t *h = &fs->session;
    uint32_t remaining = h->total_length - h->written; /* written <= total_length always holds; no underflow */
    if (len > remaining) {
        return PLUGINFS_ERR_INVALID; /* overflow-safe: this is the only comparison, no addition of len happens on this path */
    }
    uint32_t end_byte = h->written + len; /* safe: len <= remaining, so end_byte <= total_length, which already fits uint32_t (checked at write_begin) */

    uint32_t end_block_needed = h->start_block + blocks_needed(end_byte);
    if (end_block_needed > h->next_erase_block) {
        uint32_t erase_count = end_block_needed - h->next_erase_block;
        if (fs->dev->erase(fs->dev->ctx, h->next_erase_block, erase_count) != 0) {
            return PLUGINFS_ERR_IO;
        }
        h->next_erase_block = end_block_needed;
    }
    if (fs->dev->write(fs->dev->ctx, h->start_block, h->written, buf, len) != 0) {
        return PLUGINFS_ERR_IO;
    }
    fs->digest->update(h->digest_state, buf, len);
    h->written = end_byte;
    return PLUGINFS_OK;
}

/* Shared by pluginfs_write_end()'s short-write rejection and
 * pluginfs_write_abort() - both close a session that never reaches
 * final(), so whatever init() acquired needs releasing the same way
 * final() would (see pluginfs.h's comment on pluginfs_digest_ops_t.abort).
 * A no-op for a digest_ops with nothing to release (abort == NULL). */
static void digest_release(const pluginfs_digest_ops_t *digest, uint8_t state[PLUGINFS_DIGEST_STATE_LEN]) {
    if (digest->abort != NULL) {
        digest->abort(state);
    }
}

/* The one commit behind a finished write, a removal and a write given up: the table without row `drop`
 * (-1: none) and with row `finished` (-1: none) settled under the digest of its bytes. */
static pluginfs_err_t commit_rows(pluginfs_t *fs, int drop, int finished, const uint8_t *sha256) {
    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    uint32_t count = 0;
    for (int i = 0; i < (int)fs->entry_count; i++) {
        if (i == drop) {
            continue;
        }
        struct plugstore_entry *e = &proposed[count++];
        *e = fs->entries[i];
        if (i == finished) {
            e->dirty = 0;
            e->flags |= PLUGINFS_FLAG_OCCUPIED;
            memcpy(e->sha256, sha256, PLUGINFS_SHA256_LEN);
        }
    }
    return table_commit(fs, proposed, count);
}

pluginfs_err_t pluginfs_write_end(pluginfs_t *fs, pluginfs_write_handle_t *handle) {
    if (fs == NULL || handle != &fs->session || !fs->busy) {
        return PLUGINFS_ERR_INVALID;
    }
    pluginfs_write_handle_t *h = &fs->session;
    uint8_t actual[PLUGINFS_SHA256_LEN];
    pluginfs_err_t err;
    if (h->written != h->total_length) {
        digest_release(fs->digest, h->digest_state);
        err = PLUGINFS_ERR_INVALID; /* short write */
    } else if (!fs->digest->final(h->digest_state, actual)) {
        err = PLUGINFS_ERR_IO; /* no digest, so nothing says the bytes are right */
    } else if (h->has_expected && memcmp(actual, h->expected_sha256, PLUGINFS_SHA256_LEN) != 0) {
        err = PLUGINFS_ERR_CORRUPT;
    } else {
        err = commit_rows(fs, h->old_idx, (int)h->new_idx, actual); /* commit 2: frees the old copy too */
    }
    if (err != PLUGINFS_OK) {
        (void)commit_rows(fs, (int)h->new_idx, -1, NULL); /* best effort: the next mount reclaims it otherwise */
    }
    fs->busy = false;
    return err;
}

pluginfs_err_t pluginfs_write_abort(pluginfs_t *fs, pluginfs_write_handle_t *handle) {
    if (fs == NULL || handle != &fs->session || !fs->busy) {
        return PLUGINFS_ERR_INVALID;
    }
    digest_release(fs->digest, fs->session.digest_state);
    pluginfs_err_t err = commit_rows(fs, (int)fs->session.new_idx, -1, NULL); /* best-effort immediate reclaim */
    fs->busy = false;
    return err; /* even on failure, busy is cleared - the next mount's reclaim scan finishes the job */
}

/* The row a change of one stored file works on, once the store may be changed. */
static pluginfs_err_t entry_to_change(pluginfs_t *fs, const char *plugin_id, int *out_index) {
    if (fs == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    pluginfs_err_t err = ready_to_change(fs);
    if (err != PLUGINFS_OK) {
        return err;
    }
    *out_index = find_index(fs, plugin_id);
    return *out_index < 0 ? PLUGINFS_ERR_NOTFOUND : PLUGINFS_OK;
}

pluginfs_err_t pluginfs_remove(pluginfs_t *fs, const char *plugin_id) {
    int index;
    pluginfs_err_t err = entry_to_change(fs, plugin_id, &index);
    if (err != PLUGINFS_OK) {
        return err;
    }
    return pinned(fs, plugin_id) ? PLUGINFS_ERR_PINNED : commit_rows(fs, index, -1, NULL);
}

pluginfs_err_t pluginfs_defragment(pluginfs_t *fs, pluginfs_halt_instances_fn halt, void *halt_ctx) {
    if (fs == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    pluginfs_err_t err = ready_to_change(fs);
    if (err != PLUGINFS_OK) {
        return err;
    }
    fs->busy = true;
    err = defrag_once(fs, halt, halt_ctx);
    fs->busy = false;
    return err;
}

pluginfs_err_t pluginfs_read(const pluginfs_t *fs, const char *plugin_id, void *out, uint32_t out_len) {
    if (fs == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    const struct plugstore_entry *e = pluginfs_find(fs, plugin_id);
    if (e == NULL) {
        return PLUGINFS_ERR_NOTFOUND;
    }
    if (e->dirty || e->length > out_len) {
        return PLUGINFS_ERR_INVALID;
    }
    if (fs->dev->read(fs->dev->ctx, e->start_block, 0, out, e->length) != 0) {
        return PLUGINFS_ERR_IO;
    }
    return PLUGINFS_OK;
}

long pluginfs_read_at(const pluginfs_t *fs, const char *plugin_id, uint32_t at, void *out, uint32_t room) {
    const struct plugstore_entry *entry = fs != NULL ? pluginfs_find(fs, plugin_id) : NULL;
    if (entry == NULL || entry->dirty || at > entry->length) {
        return -1;
    }
    uint32_t piece = entry->length - at < room ? entry->length - at : room;
    return piece == 0 || fs->dev->read(fs->dev->ctx, entry->start_block, at, out, piece) == 0 ? (long) piece : -1;
}

/* Callers differ on the result: pluginfs_set_trusted() returns it, pluginfs_verify() ignores it. */
static pluginfs_err_t trust_commit(pluginfs_t *fs, int entry_index, bool trusted) {
    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    memcpy(proposed, fs->entries, (size_t)fs->entry_count * sizeof(struct plugstore_entry));
    if (trusted) {
        proposed[entry_index].flags |= PLUGINFS_FLAG_TRUSTED;
    } else {
        proposed[entry_index].flags &= ~PLUGINFS_FLAG_TRUSTED;
    }
    return table_commit(fs, proposed, fs->entry_count);
}

pluginfs_err_t pluginfs_verify(pluginfs_t *fs, const char *plugin_id) {
    int index;
    pluginfs_err_t err = entry_to_change(fs, plugin_id, &index);
    if (err != PLUGINFS_OK) {
        return err;
    }
    err = check_blocks(fs, &fs->entries[index], 0, 0);
    if (err == PLUGINFS_ERR_CORRUPT && (fs->entries[index].flags & PLUGINFS_FLAG_TRUSTED)) {
        /* The trust was given for bytes that are gone. Best effort: the caller learns of the mismatch either way. */
        trust_commit(fs, index, false);
    }
    return err;
}

pluginfs_err_t pluginfs_set_trusted(pluginfs_t *fs, const char *plugin_id, bool trusted) {
    int index;
    pluginfs_err_t err = entry_to_change(fs, plugin_id, &index);
    return err == PLUGINFS_OK ? trust_commit(fs, index, trusted) : err;
}

bool pluginfs_is_trusted(const pluginfs_t *fs, const char *plugin_id) {
    const struct plugstore_entry *e = pluginfs_find(fs, plugin_id);
    return e != NULL && (e->flags & PLUGINFS_FLAG_TRUSTED) != 0;
}
