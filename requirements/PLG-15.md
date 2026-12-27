# PLG-15 — What a plugin may spend, in RAM, and which RAM

## need

One RAM number would be wrong on every board, because they differ in kind: the classic ESP32 and C3 have internal SRAM only, the S3 adds 8 MB of PSRAM. Internal RAM is scarce and the only place a DMA descriptor can live; a budget not saying which RAM it spends is not a budget.

Measured from link maps: a composed set with one trivial app leaves 185,332 bytes of internal RAM free on the C3, 148,852 with the network stack and agent. The S3 panel application leaves 133,945 after its statics, and its 768,000-byte framebuffer exists only in PSRAM. So a plugin's internal-RAM appetite is bounded and its PSRAM appetite declared. A plugin needing more has found a board it does not run on, and the composer should say so at build time as for flash. Net-agent's pattern: a buffer's size comes from the target file.

## accepts

- a plugin's own static allocation is at most 4 KiB, and anything that scales with the board reads its size from the target file rather than from a constant in the plugin
- a plugin's peak internal-RAM heap while its view is on screen is at most 32 KiB, and returns to its idle figure after stop() has run
- a plugin needing more declares psram in its manifest, and composing it for a target whose psram_bytes is 0 is refused, naming both
- the peak figures come from a running image; a link map alone measures statics and is not evidence about heap
- allocation failure has a stated behaviour on every path, because on a board with no PSRAM a 32 KiB request is a plausible failure and not a theoretical one

## note

Every figure here is a native plugin's: statics out of a link map and
heap out of a running image, charged to a plugin linked into the core's
own address space. A module's RAM is its linear memory plus the runtime's
own interpreter state, allocated and returned as a unit, and nothing in
this entry is evidence about it. The line that changes most is the one
about returning to an idle figure after stop() has run: for a module that
becomes whether closing an app hands the whole instance back, which is
one of PLG-12's acceptance lines and is measured by nobody yet.
