# PLG-42 — A 256 KiB plugin-storage partition on the 4 MB board, trimmed out of both OTA slots

## need

Persistent plugin install (its design study)
was scoped to the S3 only, because `plugin/targets.json`'s prose for esp32
("no room left for a storage partition") reads as settled. No file built that
table: a real `IDF_TARGET=esp32` build without
`panel/partitions.esp32-4mb.csv` silently links the S3-shaped 7.04 MB
`panel/partitions.csv`, which overflows a 4 MB part by more than 3 MB. The
mirrored table the prose describes fills the part, but inside each slot a real
esp32 build of the empty set is 1,643,568 bytes against 2,031,616, headroom
never reached.

So trim 128 KiB off each OTA slot (to 0x1D0000) and place a 0x40000-byte
`pluginstore` partition at 0x3C0000. The trimmed slot keeps 256,976 bytes
(14%) of margin. `panel/PARTITIONS.md` has the arithmetic and the register
tension: PLG-7 (mirrored A/B) is obsolete, superseded by PLG-27's asymmetric
table (unbuilt), and this entry keeps the mirrored shape on the owner's direct
instruction, an open tension for the next reader.

## accepts

- panel/partitions.esp32-4mb.csv sums to exactly 0x400000 (4,194,304 bytes, the whole 4 MB part) and panel/sdkconfig.defaults.esp32 selects it for IDF_TARGET=esp32, where before this entry no 4 MB table existed anywhere in the tree and a plain esp32 build silently compiled against the S3-shaped 7.04 MB panel/partitions.csv instead
- a real esp32 build links clean against the new table and panel.bin fits the trimmed 0x1D0000 app slot, with the free-space margin stated against the real measured base image rather than assumed
- each OTA slot is trimmed by the same 128 KiB off its old 0x1F0000 size, keeping the table symmetric so either slot can be the currently-idle one, and the freed 256 KiB is accounted for exactly - nothing is carved from space that was already spare at the table level, because there was none
- pluginstore (offset 0x3C0000, size 0x40000) is reserved as a data partition for PluginFS (PLG-43)'s contiguous-block allocator, not a mounted filesystem - PLG-43 rejected LittleFS for this exact partition; panel/PARTITIONS.md states every offset and size so a future reader does not re-derive them
- a reflash that changes pluginstore's offset, size or existence is detected at the next boot before any stale offset is trusted
## note

2026-10-15: the 4 MB class `esp32-4mb` builds on the chain table (OTA-11),
with a 312 KiB `storage` partition. This A/B table stays the `esp32` target's.

Correction 2026-09-08 (display-fleet#330 review): `pluginstore` does not mount
as LittleFS. PLG-43 built PluginFS
(`panel/components/pluginfs/include/pluginfs.h`), a raw contiguous-block
allocator with its own ping-pong manifest, not a mounted filesystem and not an
NVS blob, because LittleFS's block chains cannot guarantee the contiguous
placement a zero-copy `esp_partition_mmap()` backend needs. This entry builds
only the partition table, proven by a real clean esp32 link, with no glass or
lab boot; wiring PluginFS to it is PLG-44.
