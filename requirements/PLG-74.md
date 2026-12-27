# PLG-74 — The safe internal-DRAM floor is a sum of real terms, not a single constant

## need

PLG-73 refuses a build that leaves under 49,152 bytes of internal DRAM free at
link time, but that number was named in conversation, not derived, and a
number a decision leans on has to carry the premise it was measured under
(MEA-1). The real floor is a sum for the moment just before the one WASM app
opens: the runtime's fixed overhead, the heaviest single plugin the image
ships and a margin taken from this project's own crash history, held against
what host, core and native capabilities leave.

The no-PSRAM and PSRAM tiers must be told apart, since PSRAM helps at run time
and not at link time. Measured, the no-PSRAM sum is 85,548 bytes, well above
PLG-73's gate, and the 4 MB esp32 board has 17,449 bytes free before any
capability, so it cannot carry the WASM runtime at all.

## accepts

- the safe minimum free-DRAM floor for opening the one open WASM app is stated as a sum: baseline (host, OS, core) + active native capabilities + WAMR's fixed overhead (static and dynamic) + the single heaviest open plugin + a stated margin, each term a re-measurable number with its own source
- the plugin term is the single heaviest plugin this composed image ships,
  never a sum across every plugin installed, because `cap_wasm.h`'s own
  design opens exactly one app at a time
- the margin is sized against a real crash-to-fix delta this project has
  actually lived (21,424 bytes, 2026-09-03), not picked arbitrarily
- the no-PSRAM tier (`esp32s3 PANEL_PSRAM=0`, and `esp32` unconditionally)
  and the PSRAM tier (`esp32s3 PANEL_PSRAM=1`) are each measured for real and
  stated separately, and the PSRAM tier's own conditional fallback
  (`cap_wasm.c`'s `linmem_alloc()`) is named rather than assumed away
- PLG-73's 49,152-byte gate is checked against this model's number (85,548 bytes for the no-PSRAM tier), and the gap (36,396 bytes) is stated for the owner to reconcile, not silently resolved either way
- the `esp32` (4 MB) board is checked against the full sum, not the runtime's overhead alone: with 17,449 bytes free at baseline it is short by 24,519 bytes for the lightest module plus margin, and that it cannot carry `cap_wasm` under the current baseline is stated plainly

## note

Built 2026-09-12; each figure was a real esp32s3 link, an esp32 4 MB link or a
QEMU console line, reproducible with `plugin/plugc.py ram` and `espsim run`,
and the numbers sit in this entry's `costs:`. Decided: this entry does not
change PLG-73's threshold. 49,152 bytes may be a considered link-time tripwire
answering a different question than 85,548, and the 36,396-byte gap is the
owner's to reconcile. `depends_on` should name PLG-73 now that it exists.
Open, highest value: boot sonos-remote-wasm with CONFIG_SPIRAM on and read the
internal/PSRAM split; until then the PSRAM tier's unconditional floor stays
85,548, and PSRAM occupancy is a separate budget. Reopen when that measurement
exists.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
