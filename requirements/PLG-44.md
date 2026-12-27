# PLG-44 — PluginFS on real flash — an esp_partition_* backend for the storage partition

## need

PLG-43 built PluginFS's allocator core and tested it against a host-memory
mock (`panel/test/pluginfs_mock.c`), never against real `esp_partition_*` I/O;
its header scoped that out as a later change. This is that change:
`panel/components/pluginfs_esp/` implements `pluginfs_backend_t` against
`esp_partition_find_first()`, `_read()`, `_write()` and `_erase_range()` for
the existing `storage` partition (an unmounted 1 MiB region;
`PLUGINFS_MAX_BLOCKS` is exactly its size).

The point is the behaviour real NOR flash has and a mock cannot: erase is slow
and synchronous, and `esp_partition_write()` does not enforce
erase-before-write, so `pluginfs.c`'s own discipline is the only guard against
silent bit-AND corruption (the mock is stricter than flash, not equivalent),
and a partially written region after a real reboot is different evidence from
a software fail-switch. It does not touch `pluginfs.c`'s allocator, the
install path or `panel/partitions.csv`. A QEMU boot could not exercise the
partition: `plugc.py` force-applies `panel/sdkconfig.qemu` for esp32c3, whose
`SINGLE_APP_LARGE` table overrides `partitions.csv` (see
the partition backend study).

## accepts

- a real esp32s3 build (`plugin/plugc.py build ... --target esp32s3`) compiles and links a new component implementing `pluginfs_backend_t` against `esp_partition_find_first()`/`_read()`/`_write()`/`_erase_range()`, targeting the `storage` partition (`ESP_PARTITION_TYPE_DATA`/`ESP_PARTITION_SUBTYPE_DATA_SPIFFS`, label `storage`), with and without the debug self-test compiled in, adding zero static internal-RAM (measured, `idf.py size-components`, both configurations)
- a real esp32c3 QEMU boot (`espsim run`) runs the self-test and reboots cleanly through it against a real `storage` partition, met once LAB-15 gave the QEMU build `panel/partitions.qemu.csv`; serial-log evidence is in `requirements/LAB-15.md`
- every backend call maps a non-`ESP_OK` `esp_err_t` to -1, as the mock does, so `pluginfs.c` sees only `PLUGINFS_ERR_IO` (checked against the pinned IDF's documented return codes); the self-test's out-of-bounds `write`, `read` and `erase` are rejected under the QEMU boot too (`requirements/LAB-15.md`)
- every `dev->write()` call site in `pluginfs.c` is preceded, in the same function, by a `dev->erase()` covering the blocks it writes - audited call by call (11 call sites) against the pinned IDF's actual `esp_partition_write()` behavior, which (unlike the mock) does not itself refuse a write to an unerased region
- a write session left dirty by a real reboot (`esp_restart()`) between `write_begin()` and `write_end()` is reclaimed by the next real `pluginfs_mount()` against partially written NOR bytes
- a two-phase NVS-tracked self-test compiles for esp32s3 and esp32c3 and runs end to end on esp32c3 QEMU: phase 0 leaves a torn write and restarts, phase 1 confirms the install survived and the torn write was reclaimed (`requirements/LAB-15.md`)

## note

2026-09-10: LAB-15 (display-fleet#412) closed the named blocker: QEMU's
esp32c3 bench build now has a `storage` partition, and `espsim run` with
`PLUGINFS_ESP_SELFTEST=1` runs the full self-test against real
`esp_partition_*` I/O (format and mount, chunked install and compare,
`pluginfs_verify()`, out-of-bounds rejection, a torn write reclaimed across a
real `esp_restart()`). Every accepts line is met on at least one real target
tier (esp32s3 link or esp32c3 QEMU boot); none is a glass claim, and `status:
done` means built and traced, as the register defines it.
