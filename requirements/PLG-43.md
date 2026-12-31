# PLG-43 — PluginFS — a contiguous-block allocator for persistent plugin storage

## need

The persistent-install design (PLG-42) decided a 256 KiB partition mounted with LittleFS for persistent plugin storage, then found LittleFS cannot guarantee a file's bytes are physically contiguous, the one property a future zero-copy `esp_partition_mmap()` load needs. FATFS and a rebuild-the-whole-partition scheme were ruled out (2026-09-08): wear-levelling indirection in one case, worse crash atomicity in the other. PluginFS is the allocator this tree needs instead: 4 KiB blocks, contiguous-only placement, a ping-pong and CRC manifest table inside the partition (not NVS, to stay clear of its quota), a streaming write API so no caller buffers a whole plugin in RAM, dirty-flag write-ahead atomicity so a crash self-heals at the next mount, a batched defrag pass, and a percentage reserve doubling as defrag scratch. This lands the allocator core, host-tested against a mock block device; it is not wired to flash, a board or the MQTT receiver, so it stays `next`.

## accepts

- a file always occupies exactly one contiguous run of blocks - install never produces, and the allocator never accepts, a split placement
- install into a fitting free run succeeds; a request that cannot fit even after a full defrag pass fails cleanly and distinguishably from a fragmentation-only failure
- the reserve percentage is never consumed by a normal install, but is available as defrag scratch, and `pluginfs_check_defrag_invariant()` states and checks the free-space-covers-the-largest-file invariant that guarantees this
- defrag triggers only on a fragmentation-caused allocation failure - never when plain first-fit already satisfies the request, and never when the request is genuinely too large even in aggregate
- a crash between a write session's dirty-set commit and its clear-dirty commit is reclaimed as free on the next mount's scan and never exposed as installed, for an install, an A/B update, and a multi-chunk streaming session alike
- an update always allocates a fresh block run and never overwrites the old copy in place; the old copy stays valid and readable at every point up to the moment the new copy is proven good, including across a crash, and an update that cannot find room fails cleanly with the old copy untouched
- defrag commits its whole relocation plan in exactly two table writes regardless of how many files move, and can stop at any single erase or write and go on from there, at the next mount or the next change: every file keeps its bytes, whatever its length and the distance (`sweep_compaction_cuts` in `panel/test/test_pluginfs.c`)
- one file that cannot be made whole never costs the others or the store: a file whose bytes do not match its digest is not moved, a planned move that no longer adds up to its digest drops that file alone, and a digest that could not be computed neither stores, moves nor drops anything
- a write that ends in a refusal gives back its blocks and its table row at once, and space reserved for a set member still to come is never given to a moved file
- mounting, storing and defragmenting take no heap of their own and a small, fixed amount of stack whatever the size of a file (`panel/test/qemu_storage.py`)
- the extended `struct plugstore_entry` (`start_block`/`block_count`/`dirty`/`new_start_block`/a trusted bit) round-trips intact through the in-partition ping-pong table, including recovery when one table page is torn by a simulated crash mid-write
- `pluginfs_verify()` re-checks stored bytes against the manifest's own digest and clears a previously-set trusted bit on a mismatch; PluginFS stores the trusted decision but never sets it itself
