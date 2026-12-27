# MEA-2 — A byte of the panel's heap is traced back to the line that allocated it

## need

Every RAM instrument here answers "how much", none "who": `idf.py size` misses
stacks, buffers and trees, and a `lv_mem_monitor()` bracket says a render cost
7,116 bytes but not which of 269 allocations.
A RAM study calls the question this leaves (where
~135 KB goes before the first reading) the highest-value RAM measurement.
`CONFIG_HEAP_TRACING_STANDALONE` records a call stack per allocation;
`addr2line` resolves it.

Around it must be built what keeps the answer honest, as each failure yields a
plausible one: a dump symbolised against the wrong binary, no reserved RISC-V
frame pointer, a full buffer looking unfilled, first-frame attribution. It
wraps every malloc and uses internal RAM, so it lives behind a Kconfig
fragment no shipped build reads, read back from the produced sdkconfig
(MEA-1's failure). Ranking is separable from booting: the emulator is esp32c3,
the problem esp32s3, so automation proves only the pipeline; a board claim
needs a board capture.

## accepts

- a composed set can be built with heap tracing on from a fragment no shipped build reads, and a build without that fragment carries no record buffer, no verb and no branch of it
- every option the fragment asks for is read back out of the sdkconfig the build produced, and a run whose options did not take is refused rather than reported
- a booted panel answers a verb that arms, stops, summarises and dumps the trace, and the window opens at the top of app_main so that what the display, NVS and the composed set allocate is inside it
- the report is a table ranked by bytes still held, each row naming the function, file and line that asked, resolved from that build's own ELF
- a row is attributed to the innermost frame outside the allocator, and the whole chain is printed under it, so the skip is arguable rather than hidden
- a capture that cannot be trusted is refused, not ranked: a record buffer that overflowed, a trace whose call-stack depth is zero, and an ELF whose SHA256 is not the one the boot banner printed
- the report states what was already allocated when the window opened, so what it attributes cannot be read as the whole heap
- the ranking half runs on a console capture and an ELF alone - no lab, no emulator and no board - so a capture off glass is symbolised the same way
- the parser and the attribution rule have controls that fail: a truncated dump, text that is not a capture, a record whose frames are all allocator frames, and an address that resolves to nothing
- a capture from a real esp32s3 board is attributed by the same report step, recorded in a glass: line
