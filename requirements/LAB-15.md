# LAB-15 — espsim's QEMU boot has a real, reachable data partition

## need

`plugin/plugc.py`'s esp32c3 branch force-applies `panel/sdkconfig.qemu`, whose
`PARTITION_TABLE_SINGLE_APP_LARGE` gives every QEMU boot exactly three
partitions (`nvs`, `phy_init`, `factory`), so no requirement depending on a
data partition can be exercised under `espsim run`; PLG-44's esp_partition
PluginFS backend refuses every QEMU boot for that reason (display-fleet#412).
The real boards' tables are not the fix: `espsim.py` pins a RISC-V QEMU and
esp32 and esp32s3 are Xtensa, which it cannot execute at all.

So the fix is a third table, `panel/partitions.qemu.csv`, honest about being
esp32c3/bench-shaped: the same three partitions plus one real `storage` data
partition after `factory`, matched to what `pluginfs_esp_backend()` searches
for. 4 MB flash holds `factory` (2 MiB; 1500K stopped fitting once mqtt-link
and lumilang-remote came, display-fleet#1234) and a 256 KiB `storage`.

## accepts

- `panel/partitions.qemu.csv` decodes (`gen_esp32part.py` against a real build's `partition_table.bin`) to `nvs`, `phy_init`, `factory` plus `storage` (`data`, `spiffs` subtype, label `storage`), all inside a 4 MB flash image
- `panel/sdkconfig.qemu` selects it (`CONFIG_PARTITION_TABLE_CUSTOM` + `CONFIG_PARTITION_TABLE_CUSTOM_FILENAME`) in place of `CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE`; no change to `plugin/plugc.py`, which already force-applies this file unchanged
- a real esp32c3 QEMU boot (`espsim run`) with `PLUGINFS_ESP_SELFTEST=1` finds the `storage` partition and runs PLG-44's real `esp_partition_*` self-test instead of refusing - the refusal log line ("no `storage` partition") stops firing and the self-test's real I/O path (phase 0/phase 1 across a real `esp_restart()`) runs in its place, read from the serial log of a real boot
- a plain `espsim run` (no self-test flag) boots exactly as before - same banner, same `@@READY`, same healthy `up_ms` - so the new partition changes nothing for every existing QEMU-tier check

## note

Sized independently of either real board: `pluginfs_esp_backend()` accepts any
whole number of 4096-byte blocks, and 256 KiB (64 blocks) exercises
multi-block writes, defrag and the torn-write self-test at real hardware's
block size. This closes display-fleet#412's emulator partition-fidelity gap
for esp32c3/QEMU only; it does not prove PLG-46's write session or PLG-41's
override path end to end, which need a real MQTT push through `espsim`.
Evidence, real esp32c3 QEMU boot, commit `d0dfbc8`: `PLUGINFS_ESP_SELFTEST=1
espsim run` passed format and mount (64 blocks), install and compare, verify,
out-of-bounds rejection, a torn write left dirty, a real `esp_restart()`, then
survival and reclaim after the reboot (ALL DONE PASS), and boot continued to
`@@READY`; the old "no `storage` partition" refusal did not appear, so every
phase PLG-44 named as blocked ran for real. Regression: a plain `espsim run`
printed no self-test lines and reached `@@READY` as any launcher boot.
