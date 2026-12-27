# PLG-47 — A plugin declares what it needs, and an install is refused before it wastes a byte

## need

A plugin's manifest may declare `requires`: other plugin ids, or component
types another plugin contributes. PLG-4 refuses an unsatisfiable set at
compose time, but runtime install (PLG-46's receiver) was never covered: a
`requires` entry missing from the running image must be refused at `begin`,
before any `data` byte, with a reason the plugin-manager can show. Fit is
checked at the same gate. A running plugin holding a zero-copy mapping into a
block that defrag would move must be stopped first; whether it restarts, and
by what, is left open.

Both checks happen once, at `begin` (PLG-16 argues against deferred failure).
A set of plugins installed together is placed as one unit, confirmed before
any member writes a byte, since a half-satisfied chain is worse than refusal.
Whether missing dependencies are fetched automatically is a separate decision.

## accepts

- an install `begin` naming a `requires` entry not present in the currently-running image's composed set is refused before any `data` chunk is accepted, with a reason distinguishing it from a fit failure
- when resolving `requires` needs installing more than one plugin, a placement exists for every member of that set before any of them writes a byte; a set where only some members fit is refused as a whole, not partially applied
- an install `begin` whose declared size cannot fit in a single contiguous free block, even after PluginFS's own defrag pass (PLG-43), is refused before any `data` chunk is accepted
- a plugin holding a live zero-copy (WAMR linear-memory) mapping into a block PLG-43's defrag needs to relocate is stopped before that block moves; defrag never relocates a block still mapped
- both checks run against the manifest declared at `begin`; neither is re-evaluated by watching `data` chunks arrive

## note

Two layers, proven at two tiers and kept separable (coordinator guidance,
2026-09-10: the plugin manager's decision logic stays testable on host, QEMU
and Android; only real flash I/O and the MQTT wire are glass-only). Decision
logic, host-tested: the all-or-nothing multi-member placement and the
per-entry defrag-relocation gate in `panel/components/pluginfs/`, with six
checks in `panel/test/test_pluginfs.c`; the `requires` check in
`panel/main/plug_requires.c`, tested against a fake image set
(`test_plug_requires.c`). Wire glue (`panel_plug_mqtt.c`'s `do_begin()`):
links on a real esp32s3 build; nothing boots a real partition table, so a
refused `begin` over the actual broker is unverified. Status stays `next`, as
PLG-46 stays `gap`, until glass shows one end to end. A stranded set
reservation is an ordinary dirty entry reclaimed by the boot-time scan. Reopen
with the PLG-46 end-to-end run.

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
