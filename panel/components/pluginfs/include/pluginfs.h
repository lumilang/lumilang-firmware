#pragma once
/* @req PLG-43
 *
 * PluginFS - a contiguous-block allocator for persistent plugin storage.
 *
 * Why this exists instead of a filesystem
 * ----------------------------------------
 * `~/research/plugin-persistent-install-design.md` designed a 256 KiB
 * `plugstore` partition mounted with LittleFS, so this project already has a
 * working, decided answer for persisting a downloaded plugin module. That
 * design's own §3 ("Reconsidered: raw partition vs LittleFS, with real
 * numbers") found the one thing LittleFS structurally cannot give: a file's
 * bytes occupying one contiguous span of the partition. A file there is a
 * chain of blocks (LittleFS's CTZ skip-list), the allocator can hand any of
 * them out anywhere, and there is no `lfs_file_mmap()` because there is
 * nothing stable to hand back a pointer to. That is not a tuning problem, it
 * is what the format is for - wear-levelling and crash-safety are bought by
 * giving up a fixed physical address, on purpose, in every block filesystem
 * this project looked at. FATFS is the same story one layer down:
 * ESP-IDF's supported way to mount it on internal flash requires the
 * `wear_levelling` component, which exists to do exactly the same
 * logical-to-physical remapping; a FAT mount that skips it would need a
 * custom `diskio` driver ESP-IDF does not document or support for this case,
 * no simpler than the allocator below. A read-only, rebuild-the-whole-image
 * format (romfs/cramfs-style) was also checked and rejected on atomicity,
 * not wear: a crash mid-rebuild leaves every installed plugin indeterminate,
 * not just the one being installed - strictly worse than this file's
 * per-install blast radius. `~/research/decisions.md`, 2026-09-08, has the
 * full alternatives survey; this paragraph is the condensed version the code
 * carries with it.
 *
 * So: PluginFS exists for the one property none of the above will give up
 * their own guarantees for - a plugin's bytes always occupy one contiguous
 * run of blocks, so a future real backend can `esp_partition_mmap()` a
 * plugin straight off flash with no read-and-copy step at all, the same way
 * `cap_wasm.c` already does for a module linked into the image. This file is
 * that allocator, host-tested and not yet wired to real flash: it owns
 * block/space bookkeeping and the manifest's atomicity; it does not talk to
 * `esp_partition_*` (there is no lab/board wiring in this change), and it
 * does not know about MQTT, HTTP or `plugc.py` - only about "here is a
 * stream of bytes, put it somewhere contiguous."
 *
 * The manifest lives in its own ping-pong table region inside this
 * partition, not in NVS - deliberately not the shape
 * `plugin-persistent-install-design.md` §4 first sketched (an NVS blob).
 * Keeping PluginFS's own metadata inside the partition it already owns
 * avoids competing with Wi-Fi credentials, `panelcfg`, `prefs`, `ota` and
 * every plugin's `cap_keep` quota for the NVS partition's 24 KiB / 756-entry
 * budget (`cap_keep.h`), and it means a PluginFS bug cannot corrupt state
 * that subsystem depends on, or vice versa - self-contained, not merely
 * convenient. The table uses a sequence-numbered, CRC-checked pair of pages
 * (see "The table region" below) - the same technique NVS itself uses
 * internally, reimplemented here scoped to this one small table.
 *
 * Streaming, not whole-buffer
 * -----------------------------
 * The write API is a session (`pluginfs_write_begin/_chunk/_end/_abort`),
 * not one call that takes a whole file in RAM. Bytes arriving over MQTT
 * (`dn/plug/{begin,data,end}`, the existing receiver's shape) or a future
 * HTTP path can be handed to `pluginfs_write_chunk()` as they come off the
 * wire; PluginFS never requires the caller to buffer a whole plugin binary
 * before writing a byte of it. Two consequences of that shape, both
 * deliberate:
 *
 * - **Erase is lazy, not up-front.** `write_begin()` reserves the blocks
 *   (they are marked occupied-by-a-dirty-entry in the manifest) but does
 *   not erase all of them immediately - that could stall a network
 *   transfer for dozens of back-to-back 4 KiB erases right as the session
 *   is opening, precisely wrong for a protocol with its own timeouts.
 *   Instead each block is erased just before the write cursor first reaches
 *   it, spreading the erase cost across the whole session.
 * - **The checksum is incremental, not a final re-read.** `write_chunk()`
 *   folds each chunk into a running digest (SHA-256 is incremental by
 *   construction) instead of `write_end()` reading the whole file back from
 *   flash to hash it. This is a compute-vs-flash-read tradeoff, not a RAM
 *   one - the running digest state is a fixed, small size regardless of
 *   file size either way; what changes is that `write_end()` costs one
 *   comparison instead of one more full-file flash read.
 *
 * The manifest entry's `dirty=1` commit still happens once, at
 * `write_begin()` - before a single byte is written - exactly as the
 * non-streaming shape this replaces did. `write_end()` is what step 3/4 of
 * "Atomicity: the dirty flag" (below) now means: finalize the incremental
 * digest, compare it, and commit.
 *
 * A concrete receiver shape (not built here): `dn/plug/begin` calls
 * `pluginfs_write_begin()` with the header's length/version/id and, if the
 * protocol includes one, the sender's expected digest; each `dn/plug/data`
 * chunk calls `pluginfs_write_chunk()`; `dn/plug/end` calls
 * `pluginfs_write_end()`; a dropped connection or an explicit cancel calls
 * `pluginfs_write_abort()`.
 *
 * The block/manifest scheme, briefly
 * -----------------------------------
 * - The partition is `PLUGINFS_BLOCK_SIZE` (4096-byte) blocks throughout.
 * - The first `PLUGINFS_TABLE_PAGES` blocks are the table region (ping-pong,
 *   below); every block after that is the data region, addressed by
 *   `start_block`/`block_count` counted from the *partition's* start (not
 *   the data region's) - the simpler of the two choices to get right, since
 *   a future real backend does `esp_partition_mmap(start_block *
 *   PLUGINFS_BLOCK_SIZE, ...)` with no extra offset arithmetic at any call
 *   site.
 * - A file occupies exactly one contiguous run of data blocks. Never split.
 * - **A file's blocks are never modified in place.** Both an update (a
 *   `write_begin()` for a `plugin_id` that already has an occupied entry)
 *   and a defrag relocation write the new/moved bytes into a *freshly
 *   allocated* run and only then atomically retire the old one - there is
 *   no in-place-overwrite path anywhere in this file. See "Atomicity: the
 *   dirty flag" below.
 * - `PLUGINFS_RESERVE_PCT_DEFAULT` percent of the data region is reserved,
 *   unallocated, off the top of the partition, always. This number has *no*
 *   real plugin-size measurement behind it yet - `PLG-12`'s own capacity
 *   note and this design doc's §3 "Capacity, provisional" both flag the same
 *   gap (no reference plugin beyond the two already measured has been built
 *   to wasm32) - so treat 25% as a placeholder that keeps the invariant
 *   below satisfiable today, not a tuned figure. It exists for: (a) an
 *   update's A/B double-buffer headroom, (b) fragmentation slack, (c)
 *   guaranteed defrag scratch space (the reserve invariant, below).
 * - Allocation is first-fit over a block-occupancy bitmap. The bitmap is
 *   never itself persisted; it is rebuilt from the manifest on every mount,
 *   the same way `plug.c`'s own set state is rebuilt from what a boot
 *   actually finds rather than trusted from a prior run.
 *
 * Atomicity: the dirty flag
 * --------------------------
 * Every manifest entry carries a `dirty` bit - the write-ahead marker that
 * makes a crash mid-session leave the partition in a state the *next* mount
 * can always resolve, never a state that has to be trusted on faith:
 *
 *   1. `write_begin()` finds a contiguous free run (first-fit; defrag-and-
 *      retry-once if fragmented) and commits a manifest entry with
 *      `dirty=1` and `start_block`/`block_count`/expected `length` already
 *      set - one atomic table write. Nothing references these blocks yet,
 *      because the entry is dirty.
 *   2. `write_chunk()` calls write the raw bytes into those blocks, lazily
 *      erasing ahead of the cursor. Slow and spread over time, not atomic -
 *      fine, see above.
 *   3. `write_end()` finalizes the incremental digest and compares it
 *      against what was expected.
 *   4. on a match, a second atomic table write clears `dirty` and sets
 *      `occupied` - and, for an update, frees the *old* entry's blocks in
 *      this same commit. On a mismatch (or a length mismatch), `write_end()`
 *      returns an error and does **not** commit anything - the dirty entry
 *      is left exactly as step 1 committed it, for the reclaim scan below
 *      to resolve. `write_abort()` is the other way a session ends: an
 *      explicit, live give-up that frees the reservation immediately
 *      instead of waiting for a reboot - a convenience, not a correctness
 *      requirement, since an aborted-but-never-called session (the device
 *      just loses power) is already exactly the crash case the next
 *      paragraph resolves on its own.
 *
 * A crash at any point before step 4's commit lands leaves a `dirty=1`
 * entry nobody could have been relying on; the boot-time reclaim scan
 * (`pluginfs_mount()`) frees those blocks and drops the entry,
 * unconditionally - whether the crash happened one chunk into a stream or
 * mid-verify. An update always allocates a *new* run through the identical
 * path a fresh install uses (one `write_begin()`/`write_end()` pair covers
 * both - the only difference is which old entry, if any, step 4 also
 * retires) - there is no fallback that overwrites the old copy's blocks in
 * place, at any point, for any reason. So there is never a window with zero
 * valid copies of a plugin: the old bytes stay valid and readable right up
 * to the moment the new copy is proven good, and if no free run fits even
 * after a defrag retry, the session fails cleanly with the old copy
 * completely untouched.
 *
 * Defrag: one batched plan, two table writes, regardless of file count
 * -----------------------------------------------------------------------
 * An earlier shape of this design committed the table once per file moved.
 * That is needless flash wear for a single logical operation, and it is
 * replaced by a batched plan: two extra manifest fields exist for exactly
 * this, `PLUGINFS_FLAG_PENDING_RELOCATION` (a `flags` bit) and
 * `new_start_block`.
 *
 *   a. Compute the whole target layout up front, in memory: process
 *      currently-occupied entries in ascending *current* `start_block`
 *      order and bump-pack them toward the front of the data region. This
 *      produces, for each entry that needs to move, a `new_start_block` -
 *      and, importantly, guarantees every relocation's destination range is
 *      disjoint from every other entry's *current, not-yet-copied* bytes
 *      (a standard compacting-GC invariant: because targets are assigned in
 *      the same ascending order the entries are packed in, an earlier
 *      entry's whole destination range always ends at or before a later
 *      entry's current start).
 *   b. For every entry that needs to move, set `pending_relocation=1` and
 *      `new_start_block` in the proposed table.
 *   c. **One** table-page commit publishes this whole plan. `start_block`
 *      is still authoritative for every entry after this commit - a crash
 *      right after it leaves every file exactly where the manifest already
 *      said it was, nothing lost or ambiguous, because nothing has been
 *      copied yet.
 *   d. Execute the physical copies one at a time, in the same ascending
 *      order the plan was built in (the ordering the disjointness argument
 *      in (a) depends on): read the old blocks, write them to
 *      `new_start_block`, and confirm by comparing against the entry's
 *      *existing* `sha256` - no recomputation of what it should be, it is
 *      the same bytes. **No table write happens here**, for any file.
 *   e. Once every planned copy is confirmed, **one** final table-page
 *      commit flips `start_block = new_start_block` and clears
 *      `pending_relocation` for every relocated entry at once. The old
 *      (pre-move) blocks become free as a side effect of this same commit -
 *      the occupancy bitmap is rebuilt from `start_block`, which now points
 *      at the new location.
 *
 *   Total table wear for an entire defrag pass, any number of files moved:
 *   **exactly two commits** (step c, step e) - the same cost as moving one
 *   file, because the plan itself, not each individual move, is the unit
 *   the manifest commits.
 *
 *   Recovery (a crash between step c and step e, found at the next
 *   `pluginfs_mount()` or by calling `pluginfs_defragment()` again): any
 *   `pending_relocation=1` entry means step e never landed. For each one,
 *   check whether the bytes already at `new_start_block` match its
 *   recorded `sha256` - if yes, step d's copy already finished for that
 *   entry and only needs finalizing; if no, redo the copy. Either way this
 *   converges to the same single combined final commit (step e) regardless
 *   of how many of the planned copies had completed before the crash.
 *
 * The defrag-scratch invariant
 * ------------------------------
 * Free space across the *whole* data region (including the reserve) must
 * always be able to hold the single largest currently-installed file. This
 * is what guarantees defrag can always find a destination for whichever
 * file its plan needs to relocate - stated as an explicit, checkable
 * invariant (`pluginfs_check_defrag_invariant()`), not left as an
 * assumption the allocator hopes holds.
 *
 * The table region
 * -----------------
 * `PLUGINFS_TABLE_PAGES` (2) blocks at the front of the partition, ping-pong
 * style. Each page holds a header (`magic`, `seq`, `entry_count`, a CRC32
 * over the entry array that follows it) then the entry array itself. To
 * write a new version: erase the page that is *not* currently active, write
 * the entries, then write the header/CRC as the *last* write to that page -
 * a page's header/CRC must not become readable-as-valid until the entries
 * behind it are fully committed, so entries-then-header is the only safe
 * order. On mount, a page is valid only if its CRC matches; of the valid
 * page(s), the higher `seq` wins; if only one page is valid the other was a
 * torn write from a crash mid-update and is ignored outright, regardless of
 * its (stale or garbage) `seq`. Beyond the CRC, mount also runs a sanity
 * pass over the chosen page's entries - a CRC only catches random
 * corruption, not internally-inconsistent-but-CRC-valid content (a bug
 * elsewhere, or corruption that happens to land right). An entry whose
 * block range falls outside the data region, whose `block_count` is zero,
 * or whose block range overlaps another occupied entry's range is dropped
 * (quarantined, not trusted) rather than crashing the mount or silently
 * believing it - the same reclaim commit that drops leftover `dirty=1`
 * entries drops these too.
 *
 * Integrity, and the trusted bit
 * ---------------------------------
 * `sha256` and `pluginfs_verify()` are a **data-integrity** check: they
 * detect corruption, truncation and incomplete writes. On their own they
 * are **not** a signature or an authenticity check - checking that bytes
 * match a digest says nothing about whether those bytes should be trusted
 * to run.
 *
 * PluginFS is, deliberately, entangled with the plugin capability *enough*
 * to carry a trust decision as part of its own per-file metadata - each
 * entry has a `trusted` bit (`PLUGINFS_FLAG_TRUSTED`), defaulting to false
 * on every fresh install, readable/settable through `pluginfs_is_trusted()`
 * / `pluginfs_set_trusted()` - but **not enough to make that decision
 * itself**. Nothing in this file has any crypto/PKI machinery, and building
 * one is not this deliverable's job. *Setting* `trusted` is entirely the
 * caller's call: the install capability (`plug_origin()`/subtask C
 * provenance-checking, out of scope here) calls `pluginfs_set_trusted(id,
 * true)` once *it* is satisfied about a plugin's origin, by whatever means
 * it uses to decide that. The one responsibility PluginFS *does* take on
 * itself: trust is tied to what `verify()` last confirmed. A `trusted` flag
 * was granted for specific bytes - the ones matching the manifest's own
 * `sha256` at the time trust was set - so if `pluginfs_verify()` ever finds
 * the on-flash bytes no longer match that digest, PluginFS clears
 * `trusted` for that entry itself, automatically, rather than letting a
 * trust decision silently outlive the bytes it was granted for. This makes
 * `verify()` a **mutating** call, not a pure read: a failing verify can
 * write the table (to clear `trusted`), so its cost/side-effect profile is
 * "usually just reads and hashes, occasionally also commits."
 * `pluginfs_set_trusted()` writes the table unconditionally, like any other
 * manifest-field change.
 *
 * Preconditions this file assumes and does (mostly) enforce
 * -------------------------------------------------------------
 * 1. **Single writer, enforced.** Nothing may call into a given
 *    `pluginfs_t` while another mutating call against the same handle is
 *    still in flight. One `fs->busy` flag is checked and set at the entry
 *    of every top-level mutating operation - `write_begin()` (which then
 *    keeps it set for the whole session, through however many
 *    `write_chunk()` calls, until `write_end()`/`write_abort()` clears it -
 *    a session is one long logical operation even though it spans many
 *    calls), `remove()`, `defragment()`, `set_trusted()`, and `verify()`
 *    (since it can write) - and cleared on that operation's completion. A
 *    second mutating call while one is already in flight is rejected
 *    cleanly with `PLUGINFS_ERR_BUSY`, the same way a second
 *    `write_begin()` is. Not real concurrency control - no locking, no
 *    queueing, no blocking-and-waiting - just a flag that turns "two things
 *    happened to the same handle at once" from silent table corruption into
 *    an immediate, clean error, which is what a single-threaded allocator
 *    over a single-threaded flash bus needs. The guard is runtime-only, not
 *    persisted: after a reboot nothing is
 *    busy in memory regardless of what is on flash, so a dirty entry left
 *    by an interrupted operation is still reclaimed by the normal mount
 *    scan exactly as before, and every operation is available again
 *    immediately.
 * 2. **No plugin instance is running against data this call might move or
 *    overwrite.** PluginFS's entire reason to exist is that a plugin's
 *    bytes sit at a fixed, contiguous flash address a future backend can
 *    `esp_partition_mmap()` and execute from directly - which means a
 *    running instance's live code pointers *are* those raw block addresses.
 *    Relocating or overwriting blocks out from under one is a correctness
 *    bug, not a nice-to-have precaution, and it is categorically not just
 *    an install-time concern - defrag can move a file nobody is installing
 *    or updating right now. **Confirming this is the plugin install
 *    capability's job, not PluginFS's** - the higher-level receiver
 *    (subtask B, not touched by this change) is the thing that knows which
 *    plugin ids are currently loaded and must check before calling *any*
 *    of write_begin/defragment here. This file does not implement that
 *    check. `pluginfs_halt_running_instances_stub()` and the
 *    `halt`/`halt_ctx` parameters below are a convenience seam PluginFS
 *    calls on its own before a defrag it triggers internally (a
 *    write_begin that hits fragmentation) - useful when a real hook exists
 *    to plug in, but not a substitute for the caller-side contract above,
 *    and not itself an enforcement mechanism.
 *
 * What is out of scope here (a later, separate change)
 * -------------------------------------------------------
 * - Real `esp_partition_*` I/O. `pluginfs_backend_t` is the seam a real
 *   backend implements; `panel/test/` carries only a host-memory mock,
 *   mirroring how `plugin/host/board/host_board.c` mocks `board.h`.
 * - Wiring `pluginfs_verify()` into the module loader. A recommended future
 *   integration point is `cap_wasm.c` calling it before `mmap`-ing a module
 *   for execution; not done here.
 *
 * What PLG-47 adds on top of this file
 * -------------------------------------
 * The two items this list used to carry - "wiring into the MQTT plugin
 * receiver" and "a real halt every running plugin instance hook" - are
 * PLG-47 (`plug.c` / `cap_wasm.c` were searched for reload/evict/unload/halt
 * and neither had one; `pluginfs_halt_running_instances_stub()` was the
 * stand-in until now). What PLG-47 actually builds, in the code below:
 *
 * - **A real per-entry halt hook.** `pluginfs_halt_running_instances_stub()`
 *   and the `halt`/`halt_ctx` parameters on `pluginfs_write_begin()` /
 *   `pluginfs_defragment()` are unchanged - a coarse, best-effort "stop
 *   everything" called once before a defrag attempt even begins, still
 *   useful as a first pass. What defrag's own relocation *decision* needs is
 *   finer: a per-entry, result-bearing "get exclusive access to this one
 *   plugin's blocks, or tell me you couldn't" - see
 *   `pluginfs_halt_entry_fn`/`pluginfs_set_halt_entry_hook()` below.
 *   `compute_defrag_plan()` calls it once for every entry its plan would
 *   otherwise relocate; a refusal leaves that one entry exactly where it is
 *   (a fixed obstacle the rest of the plan packs around) rather than failing
 *   the whole pass - a busy plugin blocking a defrag it did not ask for is
 *   not "no room", it is "not yet safe to move this one file".
 * - **Enforcing precondition 2, for the multi-plugin-set case.** Precondition
 *   2 still says the caller must not call `write_begin()`/`defragment()`
 *   while a plugin the call might move is unaccounted for - true and
 *   unchanged. What was missing for PLG-47's own "resolving requires can
 *   mean installing more than one plugin as a unit" is a way to *place* such
 *   a set atomically: `pluginfs_write_begin_set()` reserves every member
 *   before any of them may stream a byte, refusing the whole set rather than
 *   leaving a partially-satisfied one on flash; `pluginfs_write_resume()` is
 *   how a caller later opens the actual streaming session for one already-
 *   reserved member, once its own `data` bytes start arriving over whatever
 *   transport is pushing them (`panel_plug_mqtt.c` today).
 *
 * A real MQTT `requires`/dependency check - which entry a `requires` field
 * must be checked against, and how a begin header names a multi-member set -
 * is `panel/main/panel_plug_mqtt.c`'s job, not this file's; PluginFS still
 * knows nothing about MQTT, JSON, or plugin manifests.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PLUGINFS_BLOCK_SIZE          4096u
#define PLUGINFS_TABLE_PAGES         2u
#define PLUGINFS_TABLE_MAGIC         0x53464c50u /* "PLFS" little-endian */
#define PLUGINFS_MAX_ENTRIES         8u   /* PLUG_SET_MAX-bounded in practice; plug.h's own ceiling for module-backed ids */
#define PLUGINFS_MAX_BLOCKS          256u /* compile-time bound this allocator tracks: 1 MiB at 4 KiB/block, above both known target partitions (64 blocks / 256 KiB each: esp32s3 plugstore @ 0x620000, esp32 pluginstore @ 0x3C0000, PR #330) */
#define PLUGINFS_RESERVE_PCT_DEFAULT 25u /* unmeasured placeholder - see header comment */

#define PLUGINFS_PLUGIN_ID_LEN 16u
#define PLUGINFS_FILENAME_LEN  24u
#define PLUGINFS_SHA256_LEN    32u
#define PLUGINFS_VERSION_LEN   16u
/* Opaque incremental-digest state a pluginfs_digest_ops_t implementation
 * gets to use as it sees fit (e.g. mbedtls_sha256_context, ~100 bytes; the
 * host test's non-cryptographic mock digest uses far less). Sized with
 * headroom for a real SHA-256 context so a future real digest_ops swaps in
 * with no struct change here - true for mbedtls_sha256_context, not for
 * this pinned IDF's larger tf-psa-crypto psa_hash_operation_t (PLG-44's
 * panel/main/pluginfs_esp_selftest.c hits this and stores a heap-allocated
 * operation's pointer here instead). */
#define PLUGINFS_DIGEST_STATE_LEN 128u

#define PLUGINFS_FLAG_OCCUPIED           (1u << 0)
/* bit 1 was PLUGINFS_FLAG_NEEDS_REINSTALL in an earlier draft, carried over
 * from the design doc's own struct sketch - removed rather than left as a
 * documented-but-dead bit, since nothing in this PR ever sets, reads, or
 * exposes it. A future caller that needs that lifecycle can add it back
 * with a real writer/reader/accessor, the way `trusted` got one; left
 * unused here rather than reassigned, so that return is a pure addition. */
#define PLUGINFS_FLAG_PENDING_RELOCATION (1u << 2) /* defrag plan committed (step c), not yet finalized (step e) */
#define PLUGINFS_FLAG_TRUSTED            (1u << 3) /* set only by pluginfs_set_trusted(); cleared automatically by a failing pluginfs_verify() */

typedef enum {
    PLUGINFS_OK = 0,
    PLUGINFS_ERR_NOSPACE,       /* genuinely no room, even after a full defrag pass (or a request that could never fit) */
    PLUGINFS_ERR_IO,            /* a backend erase/write/read call failed */
    PLUGINFS_ERR_CORRUPT,       /* a digest did not match what was expected */
    PLUGINFS_ERR_NOTFOUND,      /* plugin id not present / not occupied */
    PLUGINFS_ERR_INVALID,       /* bad argument, or a call out of sequence (no session open, wrong handle, ...) */
    PLUGINFS_ERR_NOMEM,         /* manifest is at PLUGINFS_MAX_ENTRIES */
    PLUGINFS_ERR_TABLE_CORRUPT, /* mount found no page with a valid CRC - call pluginfs_format() first */
    PLUGINFS_ERR_BUSY,          /* a write session is already open - see precondition 1 in the file header */
    PLUGINFS_ERR_PINNED,        /* the halt-entry hook refused this id: something runs its bytes (@req PLG-49) */
} pluginfs_err_t;

/* The manifest entry. Extends plugin-persistent-install-design.md §4's
 * struct plugstore_entry with the fields a slot-based allocator needs back:
 * start_block/block_count (the pre-LittleFS raw-slot design's "slot", split
 * into an offset and a length because a file's size is no longer a fixed
 * slot count), dirty (the write-ahead atomicity marker for a write session -
 * see the file header), and new_start_block (the batched-defrag plan target
 * - valid only while PLUGINFS_FLAG_PENDING_RELOCATION is set).
 * filename/length/sha256/version/flags carry over unchanged in shape and
 * meaning. */
struct plugstore_entry {
    char     plugin_id[PLUGINFS_PLUGIN_ID_LEN]; /* NUL-padded */
    char     filename[PLUGINFS_FILENAME_LEN];   /* NUL-padded */
    uint32_t length;                             /* bytes actually written */
    uint8_t  sha256[PLUGINFS_SHA256_LEN];         /* digest of the file's bytes */
    char     version[PLUGINFS_VERSION_LEN];       /* NUL-padded */
    uint8_t  flags;          /* bit 0 occupied, bit 1 unused (see PLUGINFS_FLAG_PENDING_RELOCATION's comment), bit 2 pending_relocation, bit 3 trusted */
    uint8_t  dirty;           /* write-ahead marker for an in-flight write session; see the file header */
    uint16_t start_block;     /* absolute block index from the partition start; authoritative even while a relocation is pending */
    uint16_t block_count;     /* contiguous run length, in blocks */
    uint16_t new_start_block; /* batched-defrag plan target; meaningful only when PENDING_RELOCATION is set */
};

/* The block device seam - mirrors plugin/host/board/host_board.c's role for
 * board.h. A real backend (not built here) implements this against
 * esp_partition_erase_range/write/read; panel/test/ carries only a
 * host-memory mock. All addressing is block-based; `byte_offset`/`len` may
 * span more than one block in a single call, matching esp_partition's own
 * flat-byte-range semantics once translated. */
typedef struct {
    void *ctx;
    int (*erase)(void *ctx, uint32_t block, uint32_t block_count);
    int (*write)(void *ctx, uint32_t block, uint32_t byte_offset, const void *data, size_t len);
    int (*read)(void *ctx, uint32_t block, uint32_t byte_offset, void *data, size_t len);
} pluginfs_backend_t;

/* The incremental digest hook, so this file needs no crypto library of its
 * own and write_chunk() never has to re-read flash to hash what it just
 * wrote. A real caller wires mbedtls SHA-256's init/update/finish in here;
 * panel/test/'s mock uses a small, deterministic non-cryptographic hash -
 * enough to prove the allocator's own logic without a crypto dependency in
 * a host-only test. `state` is caller-allocated (PLUGINFS_DIGEST_STATE_LEN
 * bytes, zeroed or not - `init` must not assume either).
 *
 * `abort` is optional (NULL is fine) cleanup for a session that closes
 * *without* ever calling `final()` - pluginfs_write_abort() and
 * pluginfs_write_end()'s short-write rejection are both this shape: `init`
 * already ran, so any resource it acquired (the PSA-backed ops this
 * project's own ESP self-test wires in heap-allocates a
 * `psa_hash_operation_t`, since it does not fit PLUGINFS_DIGEST_STATE_LEN
 * in this pinned IDF - see pluginfs_esp_selftest.c) needs releasing exactly
 * as `final()` would, just without producing a digest. An implementation
 * with nothing to release (the host mock; a fixed-size in-place context)
 * leaves this NULL. */
typedef struct {
    void (*init)(uint8_t state[PLUGINFS_DIGEST_STATE_LEN]);
    void (*update)(uint8_t state[PLUGINFS_DIGEST_STATE_LEN], const void *data, size_t len);
    void (*final)(uint8_t state[PLUGINFS_DIGEST_STATE_LEN], uint8_t out[PLUGINFS_SHA256_LEN]);
    void (*abort)(uint8_t state[PLUGINFS_DIGEST_STATE_LEN]);
} pluginfs_digest_ops_t;

/* The stand-in for "stop every running plugin instance before we move
 * memory out from under one." See the file header's precondition 2 - the
 * real, authoritative check belongs to the install capability, not here.
 * Passing NULL to pluginfs_write_begin()/_defragment() uses this stub;
 * passing a real function is how a future caller wires its own convenience
 * hook in without pluginfs.c changing at all. */
void pluginfs_halt_running_instances_stub(void *ctx);
typedef void (*pluginfs_halt_instances_fn)(void *ctx);

/* The real per-entry gate @req PLG-47 builds: called by compute_defrag_plan()
 * once for every occupied entry its plan would otherwise relocate, before
 * that entry's blocks are copied anywhere. Returns true when it is now safe
 * to move this entry's blocks - nothing holds a live mapping into them,
 * whether because nothing was ever loaded from this plugin_id or because
 * this call itself got exclusive access by stopping it - false to refuse
 * relocating this one entry. A false leaves the entry exactly where it is;
 * defrag packs everything else its plan covers around it as a fixed
 * obstacle rather than failing the whole pass, and whether/how a stopped
 * plugin restarts afterward is deliberately not this file's decision (see
 * PLG-47's own `need`). NULL (the default after mount()) means "nothing in
 * this image can ever hold such a mapping" - true until a real WAMR loader
 * exists (PLG-12 is still a gap), and the same behavior every caller before
 * PLG-47 already got.
 *
 * write_begin(), write_begin_set(), write_resume() and remove() ask the
 * same question of every id they would write or free, and return PLUGINFS_ERR_PINNED on false, so no writer
 * can change bytes a running app depends on. @req PLG-49 */
typedef bool (*pluginfs_halt_entry_fn)(void *ctx, const char *plugin_id);

/* One member of a multi-plugin set resolved together - @req PLG-47,
 * "resolving requires can mean installing more than one plugin as a unit".
 * Every pointer is borrowed only for the duration of the
 * pluginfs_write_begin_set() call that takes an array of these; nothing
 * keeps them after it returns. expected_sha256 may be NULL, exactly like
 * pluginfs_write_begin()'s own parameter of the same name. */
typedef struct {
    const char    *plugin_id;
    const char    *filename;
    uint32_t       total_length;
    const char    *version;
    const uint8_t *expected_sha256; /* PLUGINFS_SHA256_LEN bytes, or NULL */
} pluginfs_set_member_t;

/* An in-flight write session - see "Streaming, not whole-buffer" above.
 * Fully defined here (not opaque) for the same reason pluginfs_t itself is:
 * this file does not hide its own state behind an API boundary anywhere
 * else either. Never construct or copy one directly; only
 * pluginfs_write_begin() produces a valid one. Whether a session is open at
 * all is `pluginfs_t.busy`, not a field here - one flag is the single
 * source of truth for every mutating operation, streaming session included
 * (see the file header's precondition 1); `write_chunk`/`_end`/`_abort`
 * check `fs->busy && handle == &fs->session`. */
typedef struct {
    int      old_idx;    /* -1 for a fresh install, else the fs->entries[] index this session will retire on success */
    uint32_t new_idx;     /* fs->entries[] index of this session's own (dirty) entry */
    uint32_t start_block;
    uint32_t block_count;
    uint32_t total_length;
    uint32_t written;            /* bytes accepted so far */
    uint32_t next_erase_block;   /* [start_block, next_erase_block) already erased - lazy erase cursor */
    bool     has_expected;
    uint8_t  expected_sha256[PLUGINFS_SHA256_LEN];
    uint8_t  digest_state[PLUGINFS_DIGEST_STATE_LEN];
} pluginfs_write_handle_t;

typedef struct {
    const pluginfs_backend_t   *dev;
    const pluginfs_digest_ops_t *digest;
    uint32_t total_blocks;      /* whole partition, table region included */
    uint32_t data_start_block;  /* == PLUGINFS_TABLE_PAGES */
    uint32_t data_block_count;  /* total_blocks - PLUGINFS_TABLE_PAGES */
    uint32_t reserve_pct;
    uint32_t table_active_page; /* 0 or 1 */
    uint32_t table_seq;
    uint32_t entry_count;
    struct plugstore_entry entries[PLUGINFS_MAX_ENTRIES];
    bool     occ[PLUGINFS_MAX_BLOCKS]; /* rebuilt from entries on every mount; index = absolute block */
    bool     busy;                     /* single-writer reentrancy assertion - see the file header, precondition 1 */
    pluginfs_write_handle_t session;   /* the one write session PluginFS allows open at a time - enforced, see precondition 1 */
    pluginfs_halt_entry_fn  halt_entry_fn;  /* optional per-entry defrag-relocation gate - @req PLG-47, see pluginfs_set_halt_entry_hook() */
    void                    *halt_entry_ctx;
} pluginfs_t;

/* Registers (or clears, with fn NULL) the pluginfs_halt_entry_fn hook -
 * @req PLG-47. NULL (mount()'s own default, via its memset) is correct for
 * every caller that has no live-mapping concept of its own, which is every
 * caller before PLG-47. Not itself a mutating manifest operation: no table
 * write, and it does not check/take fs->busy. */
void pluginfs_set_halt_entry_hook(pluginfs_t *fs, pluginfs_halt_entry_fn fn, void *ctx);

/* Erases the table region and writes an empty, valid table at seq 1. Call
 * once before the first pluginfs_mount() of a fresh (or wiped) partition;
 * mounting a partition with no valid table page fails with
 * PLUGINFS_ERR_TABLE_CORRUPT rather than silently formatting it. */
pluginfs_err_t pluginfs_format(const pluginfs_backend_t *dev, uint32_t total_blocks);

/* Reads the table region, picks the valid page with the higher seq, runs a
 * sanity pass (drops any entry whose block range is out of bounds, whose
 * block_count is zero, or that overlaps another occupied entry), the
 * boot-time reclaim scan (any dirty=1 entry is dropped and its blocks
 * freed), and the batched-defrag recovery scan (any pending_relocation=1
 * entry resumes and finalizes - see "Defrag" above), then rebuilds the
 * occupancy bitmap. All of the above collapse into at most one additional
 * table commit. */
pluginfs_err_t pluginfs_mount(pluginfs_t *fs, const pluginfs_backend_t *dev,
                               uint32_t total_blocks, uint32_t reserve_pct,
                               const pluginfs_digest_ops_t *digest);

/* Opens a write session for plugin_id (fresh install if none is currently
 * occupied under that id, otherwise an A/B update - same allocation path
 * either way, see the file header). Rejects (PLUGINFS_ERR_BUSY) if a
 * session is already open. On a fragmentation-caused allocation failure,
 * halts running instances (halt/halt_ctx, NULL for the stub), defragments
 * once, and retries the original allocation exactly once before failing
 * with PLUGINFS_ERR_NOSPACE; a request that could never fit (total_length
 * is 0 or exceeds the data region's usable capacity) is rejected the same
 * way without ever attempting a defrag. expected_sha256 may be NULL if the
 * caller's protocol does not supply one up front - write_end() then just
 * records whatever digest the bytes hash to, with nothing to compare
 * against. On success, `*out_handle` is set to `&fs->session`. */
pluginfs_err_t pluginfs_write_begin(pluginfs_t *fs, const char *plugin_id, const char *filename,
                                     uint32_t total_length, const char *version,
                                     const uint8_t expected_sha256[PLUGINFS_SHA256_LEN],
                                     pluginfs_halt_instances_fn halt, void *halt_ctx,
                                     pluginfs_write_handle_t **out_handle);

/* Reserves every member of `members` (n of them, n <= PLUGINFS_MAX_ENTRIES)
 * as one atomic admission - @req PLG-47, "resolving requires can mean
 * installing more than one plugin as a unit". A placement (a dirty manifest
 * entry, allocated exactly the way pluginfs_write_begin() allocates one) is
 * committed for every member before this call returns OK; if any member
 * cannot be placed (even after alloc_run()'s own one-defrag-retry, per
 * member, exactly as write_begin() would attempt), every reservation this
 * call already made is rolled back and it returns that member's error -
 * never a partially-reserved set left on flash.
 *
 * Every member here is a fresh install: a plugin_id already occupied, or
 * named twice in the same `members` array, is rejected (PLUGINFS_ERR_INVALID)
 * before anything is reserved. That is the case PLG-47 actually asks this
 * for - a missing dependency installed alongside the one requested - not a
 * general multi-item transaction API; an update mixed into a set goes
 * through pluginfs_write_begin() on its own, as today.
 *
 * This call does not itself open a streaming session for any member - see
 * pluginfs_write_resume() for that, once a given member's own `data` bytes
 * start arriving. fs->busy is held only for the duration of this call, not
 * across it: the reservations it leaves behind are ordinary dirty entries,
 * reclaimed by the next mount's boot-time scan exactly like any other, if
 * nothing ever resumes them. */
pluginfs_err_t pluginfs_write_begin_set(pluginfs_t *fs, const pluginfs_set_member_t *members, size_t n,
                                         pluginfs_halt_instances_fn halt, void *halt_ctx);

/* An entry currently reserved (dirty, not yet occupied) for plugin_id - a
 * pluginfs_write_begin_set() member not yet streamed - or NULL if none.
 * Distinct from pluginfs_find(), which only ever returns a settled
 * (occupied) entry; a caller uses this one to tell "already reserved,
 * resume it" from "needs a fresh reservation". @req PLG-47 */
const struct plugstore_entry *pluginfs_find_reserved(const pluginfs_t *fs, const char *plugin_id);

/* Binds an already-reserved (dirty, from a prior pluginfs_write_begin_set())
 * entry to a streaming session - the second half of pluginfs_write_begin(),
 * with the allocation step already done and already committed. @req PLG-47
 *
 * PLUGINFS_ERR_NOTFOUND if plugin_id names no such reservation (see
 * pluginfs_find_reserved()) - nothing to resume. Otherwise behaves exactly
 * like a fresh pluginfs_write_begin(): PLUGINFS_ERR_BUSY if a session is
 * already open, and on success `*out_handle` is a handle
 * write_chunk()/write_end()/write_abort() accept exactly as they would one
 * write_begin() produced. Always a fresh install (old_idx -1) - see
 * pluginfs_write_begin_set()'s own comment on why every set member is one. */
pluginfs_err_t pluginfs_write_resume(pluginfs_t *fs, const char *plugin_id,
                                      const uint8_t expected_sha256[PLUGINFS_SHA256_LEN],
                                      pluginfs_write_handle_t **out_handle);

/* Appends `len` bytes at the session's current cursor. Rejects
 * (PLUGINFS_ERR_INVALID) rather than overflowing any internal arithmetic if
 * `len` would carry the cursor past total_length - checked as `len >
 * (total_length - written)`, which cannot itself overflow, deliberately not
 * `written + len > total_length` (which can, for a large enough len). Lazily
 * erases whichever blocks this chunk newly reaches, then writes it and folds
 * it into the running digest.
 *
 * PLUGINFS_ERR_IO (the backend's erase or write failed) leaves the session
 * open, unlike every other error this file returns - the caller must call
 * pluginfs_write_abort() to release it (panel/main/pluginfs_esp_selftest.c's
 * phase0_install() does exactly this); otherwise fs->busy and the open
 * digest state stay held until the device reboots. */
pluginfs_err_t pluginfs_write_chunk(pluginfs_t *fs, pluginfs_write_handle_t *handle, const void *buf, uint32_t len);

/* Finalizes the session: rejects (leaving the dirty entry on flash for the
 * next mount's reclaim scan, and closing the session either way) if fewer
 * than total_length bytes were written, or if the finalized digest does not
 * match expected_sha256 (when one was given). On success, commits the
 * atomic flip (dirty->occupied, old entry - if any - freed) and closes the
 * session. */
pluginfs_err_t pluginfs_write_end(pluginfs_t *fs, pluginfs_write_handle_t *handle);

/* Gives up on an open session immediately: frees its reservation right now
 * (one table commit) instead of waiting for the next mount's reclaim scan,
 * and closes the session. A convenience for a live cancel (dropped
 * connection, bad length spotted early, caller changed its mind) - not a
 * correctness requirement, since an aborted-but-never-called session (the
 * device simply loses power) is already exactly the crash case the mount
 * scan resolves on its own. */
pluginfs_err_t pluginfs_write_abort(pluginfs_t *fs, pluginfs_write_handle_t *handle);

/* Drops an occupied entry and frees its blocks. Not part of any crash-safety
 * scenario this change tests (nothing calls it from a write path yet);
 * included because a bump/free allocator without a release path is not a
 * complete one. */
pluginfs_err_t pluginfs_remove(pluginfs_t *fs, const char *plugin_id);

/* Runs one batched defrag pass - see "Defrag: one batched plan, two table
 * writes" above. Used internally by pluginfs_write_begin() on a
 * fragmentation-caused failure; exposed directly for tests and for a future
 * explicit "defragment now" console/tool verb. Refuses
 * (PLUGINFS_ERR_NOSPACE) rather than proceeding if
 * pluginfs_check_defrag_invariant() does not hold, since that invariant is
 * what guarantees a destination exists for every relocation the plan might
 * need. If a prior pass's plan was left committed but not finalized (a
 * crash between step c and step e), this resumes and finalizes that plan
 * instead of computing a new one - the same recovery pluginfs_mount() runs
 * automatically at boot. */
pluginfs_err_t pluginfs_defragment(pluginfs_t *fs, pluginfs_halt_instances_fn halt, void *halt_ctx);

/* Reads an occupied, non-dirty entry's bytes back out. Does not verify them
 * - see pluginfs_verify() for that. */
pluginfs_err_t pluginfs_read(const pluginfs_t *fs, const char *plugin_id, void *out, uint32_t out_len);

/* Recomputes the digest of an occupied entry's stored bytes and compares it
 * against the manifest's own recorded sha256. A data-integrity check, not
 * an authenticity one - see "Integrity, and the trusted bit" above. Returns
 * PLUGINFS_OK on a match, PLUGINFS_ERR_CORRUPT on a mismatch (whether the
 * stored bytes or the manifest's own sha256 field is what changed - either
 * way the two no longer agree, which is what this checks), PLUGINFS_ERR_BUSY
 * if another mutating call is in flight, or PLUGINFS_ERR_NOTFOUND. **Not a
 * pure read**: on a mismatch, this clears the entry's `trusted` flag and
 * commits that change (one table write) - see the file header. Not wired
 * anywhere by this change; a recommended future integration point is the
 * module loader calling this before mmap-ing a file for execution. Takes a
 * non-const `pluginfs_t *` for exactly that reason. */
pluginfs_err_t pluginfs_verify(pluginfs_t *fs, const char *plugin_id);

/* Sets or clears an entry's trusted bit and commits it (one table write).
 * PluginFS stores this decision, it does not make it - see the file header;
 * the caller (the install capability, via plug_origin() or whatever
 * provenance check it uses) decides when to call this. */
pluginfs_err_t pluginfs_set_trusted(pluginfs_t *fs, const char *plugin_id, bool trusted);

/* Current value of an entry's trusted bit. False for a plugin_id that is
 * not found or not occupied - "not known to be trusted" is the safe default
 * for a lookup miss, not an error a caller has to special-case. */
bool pluginfs_is_trusted(const pluginfs_t *fs, const char *plugin_id);

const struct plugstore_entry *pluginfs_find(const pluginfs_t *fs, const char *plugin_id);

/* Free blocks in the region a normal write session may allocate into (the
 * data region minus the reserve). Does not include the reserve - see
 * pluginfs_check_defrag_invariant() for the reserve-inclusive figure. */
uint32_t pluginfs_free_blocks(const pluginfs_t *fs);

/* block_count of the largest currently-occupied entry, 0 if none. */
uint32_t pluginfs_largest_entry_blocks(const pluginfs_t *fs);

/* True iff free space across the whole data region (reserve included) can
 * hold the single largest currently-installed file - the invariant that
 * guarantees pluginfs_defragment()'s plan always has a destination for
 * whichever file it needs to move. */
bool pluginfs_check_defrag_invariant(const pluginfs_t *fs);

#ifdef __cplusplus
}
#endif
