# PLG-12 — A plugin installed at run time is a MicroPython app, and no image carries WAMR

## need

A panel takes new apps without a reflash. One runtime does that: MicroPython (cap_python, PLG-102), with apps from the
store (PLG-103). A second runtime for the same job doubles the flash, the capability adapters and the tests, so the
WebAssembly runtime (WAMR) left every image on 2026-12-25 (DEC-437). A plugin that needs C is composed at build (PLG-1).
A capability reaches apps through its MicroPython adapter (`cap_*_python.c`), and the grants a manifest asks for
(PLG-104, PLG-105) bound what an app may open.

## accepts

- no image composes WAMR, a module host or a `.wasm` plugin: plugin/caps/cap_wasm is gone and `plugc.py` has no bundle step
- the calculator in every shipped set is the native `calculator`, with the same document and the same checks
- a runtime-installed app is a MicroPython app from the store's apps.json, installed without a reflash (PLG-103)
- WAMR stays only on the host, in tools/wasmsim, to run the engine's render.wasm; its pin is tools/wasmsim/wamr.yml

## note

Cost removed on esp32s3 16 MB, from the linked map of main ee4edd63: WAMR 73,681 B, cap_wasm 3,468 B and
calculator-wasm 10,257 B of code and rodata (87,406 B), and 2,074 B of static DRAM. MicroPython's own cost on the same
image is 131,936 B of code and rodata, 120 B of IRAM and 791 B of static DRAM; a MicroPython calculator runs in a 7,168 B heap
[host, 32-bit]. Python apps are composed only where PSRAM is (python-host), so a board without PSRAM takes no runtime-installed app yet.
A Python app runs in the panel's process: the boundary is the `lumilang` module and the grants, not a memory sandbox.
