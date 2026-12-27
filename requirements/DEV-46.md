# DEV-46 — A panel's health line says how full its NVS partition is and which namespaces fill it

## need

Every partition table gives NVS 24 KB, six pages of 126 entries, and many writers share it: the
configuration, Wi-Fi, OTA, the clock, outputs, the store, the identity's blobs, ESP-IDF's Wi-Fi and
PHY entries, and one cap_keep namespace per plugin, which has no fixed size. A full partition refuses
writes, and no board said how full it was, so whether the partition must grow could not be answered.
The health line read off the broker carries the counts and the namespaces holding the most entries.
Read on QEMU, the configuration was the main consumer: 118 keys, kept twice (`panelcfg` and
`panelprev`, 262 of 307 used entries). Each is now one blob, which every board gets by an update.

## accepts

- up/health and the HEALTH verb carry an nvs object: used, free and total entries and the namespace count of the default partition, as nvs_get_stats reports them
- its top names at most five namespaces with the most used entries, each with its nvs_get_used_entry_count, largest first, none twice and none empty
- the namespace walk runs only when the used entries or the namespace count changed since the last health line; otherwise a health line costs one nvs_get_stats
- the object is appended whole or not at all, after every other field, so a buffer too small drops it and never a field published before
- on QEMU esp32s3 and esp32c3 the figures are read after a fresh boot and after setup (Wi-Fi, a setup line, one plugin keeping a value), and the second shows more entries used
- a board's up/health carries the object after the next dev-channel update (owner-test issue)
- `panelcfg` and `panelprev` each hold the configuration as one blob, `config`: a format version, the records' length and CRC-32, then one record per key under the per-key layout's name and type
- the first boot of an update copies each namespace's keys into the blob unchanged (an absent key stays absent), reads the blob back, and erases the keys only once it read back equal and the image is confirmed; until then a rollback to the older image finds its keys
- a power cut after any NVS write of that copy, of a setup line kept (`panelprev`, then `panelcfg`) or of a `setup restore` leaves the configuration before or after it readable, never none or a mix (host test, fake NVS cut after each write; a cut inside one blob write rests on ESP-IDF replacing a blob whole)
- a blob of an unknown version or with a bad CRC is not used: the panel boots `panelprev`, else no board, and its log says which
- an older image booted after the keys were erased finds no `id`, boots not set up and takes a setup line (QEMU)
- every stored field is read and written from one table of key, member and default: each field comes back from the blob as stored, and a key never written reads its default (rot as mounted, bat -1,0,-1,0, the board file's keys without k0), on the host against the fake NVS
- on QEMU esp32s3 and esp32c3, a board set up twice by the previous image and updated shows fewer used entries in health `nvs`, and a kept setup line spends fewer entries than before
