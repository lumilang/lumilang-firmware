# PLG-73 — A composed image is refused, mechanically, when it leaves too little internal RAM free

## need

A real esp32s3 board crashed with 28,550 bytes of internal RAM free at link
time (mqtt-link's task stack, `TCPOPEN`, 2026-09-03), after the tools that
measure that headroom (RAM-MEASURING.md, `plugc.py ram`) already existed: a
figure nobody is refused for crossing protects nothing. `plugc.py build()`
already refuses a set that does not fit its app slot (PLG-14); internal RAM
gets the same refusal at the same call site.

The floor is 48 KiB (49,152 bytes) of internal DRAM free at link time on
every shipping chip `plugc.py` composes for (`esp32`, `esp32s3`); `esp32c3`,
the bench chip no one ships, is exempt. Below it, `plugc.py build`, and so
CI's `panel app (esp32s3)` job, fails with the measured figure and the floor.

## accepts

- a real link of any composed set, on any *shipping* target `plugc.py`
  builds for (`esp32`, `esp32s3` — `esp32c3` is exempt, see `note`), fails
  `plugc.py build` (and so fails CI's real esp32s3 build, which reaches it
  through no extra wiring — it already calls `plugc.py build`) when free
  internal DRAM at link time drops below this entry's stated floor
- the failure names the measured free-byte figure and the floor, not only
  that the build is refused
- the floor is stated once, in this entry's `costs` map, and the check
  reads it from the register rather than carrying a second copy in
  `plugin/plugc.py`
- this is RAM-MEASURING.md method 1's whole-image, link-time reading (read
  directly off `idf.py size`'s own total/used/free accounting, not summed
  from `component_diram()`'s per-archive figures — sidestepping rather than
  re-deriving the archive-sum-vs-whole-image gap that file names) — it
  cannot see a task stack's `xTaskCreate` request or a buffer allocated
  after boot, and the refusal message says so

## note

`plugin/plugc.py`'s `refuse_if_ram_under()`, `whole_image_diram_free()` and
`ram_floor()`, called from `build()` right after `refuse_if_over()`, the
flash-side refusal this mirrors; CI reaches it through `plugc.py --target
esp32s3 build`, with no workflow edit.

`refuse_if_ram_under()` returns at once for `esp32c3`, the test `build()`
already uses for its QEMU branch: lab and QEMU sets make no claim about a
shipped device. Checked on esp32c3/v6.1: a set with `net-agent`,
`sonos-remote` and `dlna-renderer` linked with 93,237 bytes free and built
regardless of the floor.

Checked on esp32s3/v6.1 in a lab: `launcher` alone left 111,322 bytes free
and `plugc.py build` returned 0. The figure for the set CI ships is in
the project's decision notes, not restated here.

The slot-size check that runs is ESP-IDF's
`components/partition_table/check_sizes.py`, inside every `idf.py build`
(`panel/PARTITIONS.md`).
