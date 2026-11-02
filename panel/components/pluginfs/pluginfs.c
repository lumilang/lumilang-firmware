/* @req PLG-43
 *
 * See include/pluginfs.h for what this is and why it exists instead of a
 * filesystem. This file is the allocator: block bookkeeping, the ping-pong
 * table region, the streaming write session, and the batched-defrag plan -
 * everything the header documents at length.
 *
 * Internal shape worth stating once: `table_commit()` is the one function
 * that ever mutates `fs->entries`/`fs->entry_count`/the bitmap, and it only
 * does so *after* the flash write it represents has actually landed - on
 * any failure `fs` is left exactly as it was before the call. Every
 * mutating public entry point is built by proposing a new entries array in
 * a local copy and handing it to `table_commit()`, never by mutating
 * `fs->entries` ahead of the write that is supposed to make that mutation
 * durable. That is what makes "a crash between two commits leaves fs
 * exactly at the first commit" true by construction rather than by care
 * taken at every call site.
 */
#include "pluginfs.h"

#include <stdlib.h>
#include <string.h>

/* ---- CRC32 (poly 0xEDB88320, the standard/zlib one), bit-by-bit - the
 * table is written a few hundred bytes at a time, on mount/write/defrag
 * only, so a lookup table isn't worth the code size. ---- */
#if defined(ESP_PLATFORM) && defined(__has_include) && __has_include("esp_rom_crc.h")   /* on a chip: the mask ROM routine, the same value (panel/main/crc32_standard.h) */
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

/* Forward-declared: defined near pluginfs_remove()/pluginfs_write_abort()
 * (its two original callers), used earlier in this file by
 * pluginfs_write_begin_set()'s rollback path (@req PLG-47). */
static pluginfs_err_t commit_without_index(pluginfs_t *fs, uint32_t idx);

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

static void digest_oneshot(const pluginfs_digest_ops_t *ops, const void *data, size_t len, uint8_t out[PLUGINFS_SHA256_LEN]) {
    uint8_t state[PLUGINFS_DIGEST_STATE_LEN];
    ops->init(state);
    ops->update(state, data, len);
    ops->final(state, out);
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

/* ---- Batched defrag: plan / execute / finalize. See the file header,
 * "Defrag: one batched plan, two table writes". Shared between
 * pluginfs_defragment() (which computes a fresh plan) and pluginfs_mount()
 * (which resumes a plan a prior crash left committed but not finalized) -
 * both call defrag_execute_copies() then defrag_finalize() the same way.
 * ---- */

/* Fills `order` with the indices of every entry whose flags match
 * `flag_mask`, ascending by `start_block` (insertion sort - at most
 * PLUGINFS_MAX_ENTRIES items, not worth a better algorithm). Returns the
 * count. Shared by compute_defrag_plan() (OCCUPIED entries, in the
 * proposed/target array) and defrag_execute_copies() (PENDING_RELOCATION
 * entries, in the live array) - both need the same "process in ascending
 * current-position order" shape, just different flags and arrays. */
static uint32_t collect_sorted_by_start(const struct plugstore_entry *entries, uint32_t count,
                                         uint8_t flag_mask, uint32_t *order) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (entries[i].flags & flag_mask) {
            order[n++] = i;
        }
    }
    for (uint32_t a = 0; a < n; a++) {
        for (uint32_t b = a + 1; b < n; b++) {
            if (entries[order[b]].start_block < entries[order[a]].start_block) {
                uint32_t t = order[a];
                order[a] = order[b];
                order[b] = t;
            }
        }
    }
    return n;
}

static bool pinned(const pluginfs_t *fs, const char *plugin_id) {
    return fs->halt_entry_fn != NULL && !fs->halt_entry_fn(fs->halt_entry_ctx, plugin_id);
}

/* @req PLG-47 - the packing loop below now treats an entry
 * fs->halt_entry_fn refuses to move as a fixed obstacle rather than
 * silently moving it anyway. Ascending start_block order (collect_sorted_by_
 * start()'s own contract) is what keeps this correct with no lookahead: at
 * the moment this loop reaches entry E, `cursor` already reflects every
 * decision made for entries before it (compacted or left fixed), and
 * because every entry's original span starts at or after the end of every
 * earlier entry's original span (they do not overlap), `cursor` can never
 * have advanced past E's own original start_block - the same disjointness
 * argument the file header states for the all-movable case, now proven
 * entry-by-entry as each one is classified instead of assumed for the whole
 * plan up front. A fixed entry contributes to the rest of the plan by
 * pushing `cursor` past its own (unchanged) end, exactly as if a movable
 * entry had been placed there instead - so later entries still pack as
 * tightly as an obstacle allows, never overlapping one. */
static void compute_defrag_plan(pluginfs_t *fs, struct plugstore_entry *proposed, bool *any_move) {
    uint32_t order[PLUGINFS_MAX_ENTRIES];
    uint32_t n = collect_sorted_by_start(proposed, fs->entry_count, PLUGINFS_FLAG_OCCUPIED, order);
    uint32_t cursor = fs->data_start_block;
    *any_move = false;
    for (uint32_t k = 0; k < n; k++) {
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

        bool can_move = !pinned(fs, e->plugin_id);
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

/* Streams `length` bytes at `block` through `scratch` (one
 * PLUGINFS_BLOCK_SIZE at a time - never the whole file in RAM at once,
 * matching write_chunk()'s own discipline), feeding every block into
 * `digest`. If `dst_block` is non-NULL each block read is also written
 * there before being hashed (a copy-and-verify pass); if NULL, the block is
 * only read and hashed (a verify-only pass, for the resume check below).
 * Returns false on any backend I/O failure. */
static bool stream_copy_and_digest(pluginfs_t *fs, uint32_t src_block, const uint32_t *dst_block,
                                    uint32_t length, uint8_t scratch[PLUGINFS_BLOCK_SIZE],
                                    uint8_t out_digest[PLUGINFS_SHA256_LEN]) {
    uint8_t state[PLUGINFS_DIGEST_STATE_LEN];
    fs->digest->init(state);
    uint32_t remaining = length;
    uint32_t sb = src_block;
    uint32_t db = dst_block != NULL ? *dst_block : 0;
    while (remaining > 0) {
        uint32_t chunk = remaining < PLUGINFS_BLOCK_SIZE ? remaining : PLUGINFS_BLOCK_SIZE;
        if (fs->dev->read(fs->dev->ctx, sb, 0, scratch, chunk) != 0) {
            return false;
        }
        if (dst_block != NULL) {
            /* Erased just-in-time, one block immediately before the write
             * it is for - never the whole destination range up front.
             * Source and destination can overlap: a defrag relocation
             * whose shift is smaller than the entry's own length (a large
             * file moving a short distance) has its destination's tail
             * inside its own source's range. Bulk-erasing the whole
             * destination range before copying - the natural-looking
             * alternative, and what this function did until this was
             * caught by a real test failure - can erase a source block
             * this same loop has not read yet. Per-block, read-then-erase-
             * then-write is safe here because destination never moves past
             * its own source (the caller only ever shifts an entry toward
             * lower block numbers): any source block a later iteration
             * still needs was written as a destination, if at all, only in
             * an *earlier* iteration - by the time this block's own read
             * above ran, nothing later could have touched it yet. */
            if (fs->dev->erase(fs->dev->ctx, db, 1) != 0) {
                return false;
            }
            if (fs->dev->write(fs->dev->ctx, db, 0, scratch, chunk) != 0) {
                return false;
            }
        }
        fs->digest->update(state, scratch, chunk);
        remaining -= chunk;
        sb++;
        db++;
    }
    fs->digest->final(state, out_digest);
    return true;
}

/* Step d: no table write here, for any file - see the file header. `resuming`
 * is true only for the two genuine crash-recovery callers
 * (resolve_pending_relocation() at mount, pluginfs_defragment()'s own
 * any-pending branch) - a fresh plan's destination blocks were never
 * touched, so the "already done?" check would only ever waste a full
 * read+hash there and is skipped. */
static pluginfs_err_t defrag_execute_copies(pluginfs_t *fs, bool resuming) {
    uint32_t order[PLUGINFS_MAX_ENTRIES];
    uint32_t n = collect_sorted_by_start(fs->entries, fs->entry_count, PLUGINFS_FLAG_PENDING_RELOCATION, order);
    uint8_t scratch[PLUGINFS_BLOCK_SIZE];
    for (uint32_t k = 0; k < n; k++) {
        uint32_t idx = order[k];
        const struct plugstore_entry *e = &fs->entries[idx];

        if (resuming) {
            /* Did this entry's copy already complete before a prior crash?
             * Stream-hash what's already at new_start_block and compare
             * against the entry's existing, known-good sha256 - no
             * recompute of what it should be. */
            uint8_t actual[PLUGINFS_SHA256_LEN];
            if (stream_copy_and_digest(fs, e->new_start_block, NULL, e->length, scratch, actual) &&
                memcmp(actual, e->sha256, PLUGINFS_SHA256_LEN) == 0) {
                continue; /* already done */
            }
        }

        /* No bulk erase here - stream_copy_and_digest() erases each
         * destination block just-in-time; see its own comment for why. */
        uint8_t actual[PLUGINFS_SHA256_LEN];
        uint32_t dst = e->new_start_block;
        if (!stream_copy_and_digest(fs, e->start_block, &dst, e->length, scratch, actual)) {
            return PLUGINFS_ERR_IO;
        }
        if (memcmp(actual, e->sha256, PLUGINFS_SHA256_LEN) != 0) {
            return PLUGINFS_ERR_CORRUPT;
        }
    }
    return PLUGINFS_OK;
}

/* Step e: the second and last table write of a defrag pass. */
static pluginfs_err_t defrag_finalize(pluginfs_t *fs) {
    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    memcpy(proposed, fs->entries, (size_t)fs->entry_count * sizeof(struct plugstore_entry));
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        if (proposed[i].flags & PLUGINFS_FLAG_PENDING_RELOCATION) {
            proposed[i].start_block = proposed[i].new_start_block;
            proposed[i].flags &= ~PLUGINFS_FLAG_PENDING_RELOCATION;
            proposed[i].new_start_block = 0;
        }
    }
    return table_commit(fs, proposed, fs->entry_count);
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

/* Reads both table pages and picks the valid one with the higher seq;
 * -1 if neither page's CRC checks out. */
static int select_active_page(const pluginfs_backend_t *dev,
                                struct table_header hdr_out[PLUGINFS_TABLE_PAGES],
                                struct plugstore_entry ent_out[PLUGINFS_TABLE_PAGES][PLUGINFS_MAX_ENTRIES]) {
    bool valid[PLUGINFS_TABLE_PAGES];
    for (uint32_t p = 0; p < PLUGINFS_TABLE_PAGES; p++) {
        valid[p] = read_table_page(dev, p, &hdr_out[p], ent_out[p]);
    }
    int chosen = -1;
    for (uint32_t p = 0; p < PLUGINFS_TABLE_PAGES; p++) {
        if (valid[p] && (chosen < 0 || hdr_out[p].seq > hdr_out[(uint32_t)chosen].seq)) {
            chosen = (int)p;
        }
    }
    return chosen;
}

/* The mount-time sanity + reclaim pass (see include/pluginfs.h, "The table
 * region"): drops any dirty entry, any entry failing the bounds/zero-count
 * check, and both sides of an overlapping pair; neutralizes an implausible
 * pending-relocation target on an otherwise-valid entry. Fills
 * `kept_arr`/`*kept_count` and returns true iff anything was dropped or
 * neutralized relative to `raw` (i.e. a table commit is needed to persist
 * the cleanup). */
static bool sanity_filter_entries(const struct plugstore_entry *raw, uint32_t raw_count,
                                   uint32_t data_start_block, uint32_t total_blocks,
                                   struct plugstore_entry *kept_arr, uint32_t *kept_count) {
    bool keep[PLUGINFS_MAX_ENTRIES];
    for (uint32_t i = 0; i < raw_count; i++) {
        keep[i] = entry_should_keep(&raw[i], data_start_block, total_blocks);
    }
    for (uint32_t i = 0; i < raw_count; i++) {
        if (!keep[i]) {
            continue;
        }
        for (uint32_t j = i + 1; j < raw_count; j++) {
            if (keep[j] && ranges_overlap(raw[i].start_block, raw[i].block_count, raw[j].start_block, raw[j].block_count)) {
                keep[i] = false;
                keep[j] = false;
            }
        }
    }

    bool changed = false;
    *kept_count = 0;
    for (uint32_t i = 0; i < raw_count; i++) {
        if (!keep[i]) {
            changed = true; /* dropped: dirty, or failed a sanity check */
            continue;
        }
        struct plugstore_entry e = raw[i];
        if ((e.flags & PLUGINFS_FLAG_PENDING_RELOCATION) &&
            (e.new_start_block < data_start_block || (uint32_t)e.new_start_block + e.block_count > total_blocks)) {
            /* An implausible relocation target - neutralize just the plan
             * for this one entry. start_block (already validated above)
             * stays authoritative and valid either way. */
            e.flags &= ~PLUGINFS_FLAG_PENDING_RELOCATION;
            e.new_start_block = 0;
            changed = true;
        }
        kept_arr[(*kept_count)++] = e;
    }
    return changed;
}

/* If a defrag plan was left committed but not finalized by a prior crash
 * (any entry still PENDING_RELOCATION), resume and finalize it - the same
 * recovery pluginfs_defragment() runs when called again after such a
 * crash. */
static bool any_pending_relocation(const pluginfs_t *fs) {
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        if (fs->entries[i].flags & PLUGINFS_FLAG_PENDING_RELOCATION) {
            return true;
        }
    }
    return false;
}

static pluginfs_err_t resolve_pending_relocation(pluginfs_t *fs) {
    if (!any_pending_relocation(fs)) {
        return PLUGINFS_OK;
    }
    pluginfs_err_t err = defrag_execute_copies(fs, true); /* genuine resume - see defrag_execute_copies()'s own comment */
    if (err != PLUGINFS_OK) {
        return err;
    }
    return defrag_finalize(fs);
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

    struct table_header hdr[PLUGINFS_TABLE_PAGES];
    struct plugstore_entry ent[PLUGINFS_TABLE_PAGES][PLUGINFS_MAX_ENTRIES];
    int chosen = select_active_page(dev, hdr, ent);
    if (chosen < 0) {
        return PLUGINFS_ERR_TABLE_CORRUPT;
    }
    fs->table_active_page = (uint32_t)chosen;
    fs->table_seq = hdr[chosen].seq;
    uint32_t raw_count = hdr[chosen].entry_count;
    struct plugstore_entry raw[PLUGINFS_MAX_ENTRIES];
    memcpy(raw, ent[chosen], (size_t)raw_count * sizeof(struct plugstore_entry));

    struct plugstore_entry kept_arr[PLUGINFS_MAX_ENTRIES];
    uint32_t kept_count = 0;
    bool changed = sanity_filter_entries(raw, raw_count, fs->data_start_block, total_blocks, kept_arr, &kept_count);

    pluginfs_err_t err;
    if (changed) {
        err = table_commit(fs, kept_arr, kept_count);
        if (err != PLUGINFS_OK) {
            return err;
        }
    } else {
        fs->entry_count = raw_count;
        memcpy(fs->entries, raw, (size_t)raw_count * sizeof(struct plugstore_entry));
        rebuild_bitmap(fs);
    }

    return resolve_pending_relocation(fs);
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
        if ((fs->entries[i].flags & PLUGINFS_FLAG_OCCUPIED) &&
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
     * tree yet (plug.c / cap_wasm.c both searched). This stub exists so a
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
    bool any_move = false;
    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    memcpy(proposed, fs->entries, (size_t)fs->entry_count * sizeof(struct plugstore_entry));
    compute_defrag_plan(fs, proposed, &any_move);
    if (!any_move) {
        return PLUGINFS_OK;
    }
    pluginfs_err_t err = table_commit(fs, proposed, fs->entry_count);
    if (err != PLUGINFS_OK) {
        return err;
    }
    err = defrag_execute_copies(fs, false); /* a fresh plan - nothing at any destination yet */
    if (err != PLUGINFS_OK) {
        return err;
    }
    return defrag_finalize(fs);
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
static pluginfs_err_t commit_dirty_entry(pluginfs_t *fs, const char *plugin_id, const char *filename,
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
    if (fs->busy) {
        return PLUGINFS_ERR_BUSY;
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
    int old_idx = find_index(fs, plugin_id);
    uint32_t need = blocks_needed(total_length);
    uint32_t start;
    pluginfs_err_t err = alloc_run(fs, need, halt, halt_ctx, &start);
    if (err != PLUGINFS_OK) {
        fs->busy = false;
        return err;
    }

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
    if (fs->busy) {
        return PLUGINFS_ERR_BUSY;
    }
    uint32_t total_need;
    pluginfs_err_t verr = validate_set_members(fs, members, n, &total_need);
    if (verr != PLUGINFS_OK) {
        return verr;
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
        pluginfs_err_t err = defrag_once(fs, halt, halt_ctx);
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
    pluginfs_err_t err = table_commit(fs, final_entries, fs->entry_count + (uint32_t)n); /* the one commit */
    fs->busy = false;
    return err;
}

pluginfs_err_t pluginfs_write_resume(pluginfs_t *fs, const char *plugin_id,
                                      const uint8_t expected_sha256[PLUGINFS_SHA256_LEN],
                                      pluginfs_write_handle_t **out_handle) {
    if (fs == NULL || out_handle == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    if (fs->busy) {
        return PLUGINFS_ERR_BUSY;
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

pluginfs_err_t pluginfs_write_end(pluginfs_t *fs, pluginfs_write_handle_t *handle) {
    if (fs == NULL || handle != &fs->session || !fs->busy) {
        return PLUGINFS_ERR_INVALID;
    }
    pluginfs_write_handle_t *h = &fs->session;
    if (h->written != h->total_length) {
        digest_release(fs->digest, h->digest_state);
        fs->busy = false;
        return PLUGINFS_ERR_INVALID; /* short write; dirty entry left for the mount reclaim scan */
    }
    uint8_t actual[PLUGINFS_SHA256_LEN];
    fs->digest->final(h->digest_state, actual);
    if (h->has_expected && memcmp(actual, h->expected_sha256, PLUGINFS_SHA256_LEN) != 0) {
        fs->busy = false;
        return PLUGINFS_ERR_CORRUPT; /* dirty entry left for the mount reclaim scan; nothing committed here */
    }

    struct plugstore_entry final_entries[PLUGINFS_MAX_ENTRIES];
    uint32_t final_count = 0;
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        if ((int)i == h->old_idx) {
            continue; /* freed in this same commit */
        }
        struct plugstore_entry e = fs->entries[i];
        if (i == h->new_idx) {
            e.dirty = 0;
            e.flags |= PLUGINFS_FLAG_OCCUPIED;
            memcpy(e.sha256, actual, PLUGINFS_SHA256_LEN);
        }
        final_entries[final_count++] = e;
    }
    pluginfs_err_t err = table_commit(fs, final_entries, final_count); /* commit 2 */
    fs->busy = false;
    return err;
}

/* Commits fs->entries with index `idx` dropped - the shared shape behind
 * both pluginfs_remove() (dropping an occupied entry) and
 * pluginfs_write_abort() (dropping the in-flight dirty one). */
static pluginfs_err_t commit_without_index(pluginfs_t *fs, uint32_t idx) {
    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    uint32_t count = 0;
    for (uint32_t i = 0; i < fs->entry_count; i++) {
        if (i != idx) {
            proposed[count++] = fs->entries[i];
        }
    }
    return table_commit(fs, proposed, count);
}

pluginfs_err_t pluginfs_write_abort(pluginfs_t *fs, pluginfs_write_handle_t *handle) {
    if (fs == NULL || handle != &fs->session || !fs->busy) {
        return PLUGINFS_ERR_INVALID;
    }
    digest_release(fs->digest, fs->session.digest_state);
    pluginfs_err_t err = commit_without_index(fs, fs->session.new_idx); /* best-effort immediate reclaim */
    fs->busy = false;
    return err; /* even on failure, busy is cleared - the next mount's reclaim scan finishes the job */
}

pluginfs_err_t pluginfs_remove(pluginfs_t *fs, const char *plugin_id) {
    if (fs == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    if (fs->busy) {
        return PLUGINFS_ERR_BUSY;
    }
    if (pinned(fs, plugin_id)) {
        return PLUGINFS_ERR_PINNED;
    }
    fs->busy = true;
    int idx = find_index(fs, plugin_id);
    if (idx < 0) {
        fs->busy = false;
        return PLUGINFS_ERR_NOTFOUND;
    }
    pluginfs_err_t err = commit_without_index(fs, (uint32_t)idx);
    fs->busy = false;
    return err;
}

pluginfs_err_t pluginfs_defragment(pluginfs_t *fs, pluginfs_halt_instances_fn halt, void *halt_ctx) {
    if (fs == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    if (fs->busy) {
        return PLUGINFS_ERR_BUSY;
    }
    fs->busy = true;

    if (!pluginfs_check_defrag_invariant(fs)) {
        fs->busy = false;
        return PLUGINFS_ERR_NOSPACE;
    }
    halt_instances(halt, halt_ctx);

    pluginfs_err_t err;
    if (any_pending_relocation(fs)) {
        /* Resume a plan a prior call left committed but not finalized,
         * rather than computing a new one on top of it. */
        err = defrag_execute_copies(fs, true);
        if (err == PLUGINFS_OK) {
            err = defrag_finalize(fs);
        }
        fs->busy = false;
        return err;
    }

    struct plugstore_entry proposed[PLUGINFS_MAX_ENTRIES];
    memcpy(proposed, fs->entries, (size_t)fs->entry_count * sizeof(struct plugstore_entry));
    bool any_move = false;
    compute_defrag_plan(fs, proposed, &any_move);
    if (!any_move) {
        fs->busy = false;
        return PLUGINFS_OK; /* already packed - zero table writes */
    }
    err = table_commit(fs, proposed, fs->entry_count); /* step c */
    if (err != PLUGINFS_OK) {
        fs->busy = false;
        return err;
    }
    err = defrag_execute_copies(fs, false); /* step d - a fresh plan, no table writes */
    if (err != PLUGINFS_OK) {
        fs->busy = false;
        return err;
    }
    err = defrag_finalize(fs); /* step e */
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
    if (fs == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    if (fs->busy) {
        return PLUGINFS_ERR_BUSY;
    }
    fs->busy = true;
    int idx = find_index(fs, plugin_id);
    if (idx < 0) {
        fs->busy = false;
        return PLUGINFS_ERR_NOTFOUND;
    }
    const struct plugstore_entry *e = &fs->entries[idx];
    uint8_t *buf = malloc(e->length);
    if (buf == NULL) {
        fs->busy = false;
        return PLUGINFS_ERR_IO;
    }
    int rc = fs->dev->read(fs->dev->ctx, e->start_block, 0, buf, e->length);
    if (rc != 0) {
        free(buf);
        fs->busy = false;
        return PLUGINFS_ERR_IO;
    }
    uint8_t actual[PLUGINFS_SHA256_LEN];
    digest_oneshot(fs->digest, buf, e->length, actual);
    free(buf);
    bool ok = memcmp(actual, e->sha256, PLUGINFS_SHA256_LEN) == 0;
    if (!ok && (fs->entries[idx].flags & PLUGINFS_FLAG_TRUSTED)) {
        /* A trust decision was granted for specific bytes; those bytes no
         * longer match, so the decision no longer applies. Best-effort: if
         * this commit itself fails, the stale trusted bit is a smaller
         * problem than the caller not learning about the corruption at
         * all, so still report CORRUPT either way. */
        trust_commit(fs, idx, false);
    }
    fs->busy = false;
    return ok ? PLUGINFS_OK : PLUGINFS_ERR_CORRUPT;
}

pluginfs_err_t pluginfs_set_trusted(pluginfs_t *fs, const char *plugin_id, bool trusted) {
    if (fs == NULL) {
        return PLUGINFS_ERR_INVALID;
    }
    if (fs->busy) {
        return PLUGINFS_ERR_BUSY;
    }
    fs->busy = true;
    int idx = find_index(fs, plugin_id);
    if (idx < 0) {
        fs->busy = false;
        return PLUGINFS_ERR_NOTFOUND;
    }
    pluginfs_err_t commit_error = trust_commit(fs, idx, trusted);
    fs->busy = false;
    return commit_error;
}

bool pluginfs_is_trusted(const pluginfs_t *fs, const char *plugin_id) {
    const struct plugstore_entry *e = pluginfs_find(fs, plugin_id);
    return e != NULL && (e->flags & PLUGINFS_FLAG_TRUSTED) != 0;
}
