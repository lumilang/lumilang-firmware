# PLG-17 — Where a second implementation language may enter, and what it must prove

## need

Rust would remove a bug class this project has hit, and whether it enters is
written down rather than re-argued. It would pay in the plugins that read
bytes from the network (about 1,800 lines), reached through plug_api_t with no
new integration mechanism. It would not pay in the capabilities, nor in the
renderer, where LVGL owns the widget tree so the lifetime checked is the
handle's and a second toolchain would enter every image.

What nobody has measured is a Rust plugin's archive and heap against PLG-14
and PLG-15, or its effect on the lab's build-time budget, which is why this is open.
The bite is elsewhere: the usable ESP-IDF Rust crates are
community-maintained, Xtensa needs Espressif's forked compiler, the boundary
check is regex over C, and a panic aborts in a shared address space.

## accepts

- a Rust plugin exporting plug_api_t composes into a set with plugc and passes the same emulator assertions as the C plugin it replaces
- its own archive and the closure it adds are measured against PLG-14, and its static and peak heap against PLG-15, on the same board
- the composer refuses an oversized Rust plugin with the same numbers and the same message it refuses a C one
- test_boundaries.py checks a Rust plugin's declared capability surface as it checks a C plugin's, rather than skipping what it cannot parse
- a Rust plugin cannot reach an ESP-IDF header its manifest did not declare, and a test demonstrates the refusal
- the lab's start-to-first-build figure is re-measured with the Rust toolchain present, and both figures are stated wherever the target time is
- the toolchain version is pinned, so two builds of the lab image a month apart contain the same compiler
- the image build fetches the toolchain with a credential rather than anonymously, because the unauthenticated rate limit is shared per source address and this cluster has already hit it
- nothing under panel/main, panel/components or plugin/caps is Rust

## note

Decided 2026-09-01, toolchain checked against primary sources: no Rust in the
core or the capabilities; one network-reading plugin, built for the bench
first and then linked for the board, measured against the existing budgets,
and failing them is the answer. The Rust version is not behind (the esp
channel follows stable within days); upstreaming is. The S3 ends the Xtensa
line, so the fork is finite. Costs on the plugin lab's scope and the lab's build-time budget: espup hits the
unauthenticated GitHub rate limit and "latest" is not reproducible. What would
flip it: Xtensa in upstream LLVM or a RISC-V board, a maintained LVGL 9.x
binding, a measured core-only plugin inside PLG-14 and PLG-15, external plugin
authorship at scale (then a Rust WebAssembly module, PLG-12), or SEC-2's
fuzzers still finding bugs in owned C.

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
