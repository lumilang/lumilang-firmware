# PLG-29 — Every plugin module clears one conformance suite, on a host, before it ships

## need

Under PLG-12 a plugin is a WebAssembly module, and it could run only in the
emulator: the harness's WASM double never interprets WebAssembly, so a host
test established only the shim's call order. "Does the calculator still add
up" was a 50-second question with a QEMU boot in it. WAMR's classic
interpreter, the one the device runs, builds for x86-64 in four seconds, so it
is built once per node and mounted into every lab beside the double, and each
run prints which it used.

The failures with modules are the same every time: wrong exported entry
points, state kept across `stop()`, a document the panel cannot render or a
person cannot hit, a trap that leaves the panel blank, a leak. These are a
floor, so one suite covers every module, joining at one line. A trap is
provoked, and RAM counts allocations, not process heap.

## accepts

- a module is executed on a host, in a tinylab, over the same WAMR classic interpreter the device runs - no emulator, no board, and the interpreter neither vendored into the repository nor downloaded per lab
- which cap_wasm a harness run used - the double or the interpreter - is chosen explicitly and printed in that run's own output
- one suite checks every module in the tree the same way, reports a line per plugin, and adding a plugin to it is one line
- a plugin that builds a module and is not in the register fails the suite rather than being skipped by it
- a module exporting anything named plug_ beyond the five entry points fails
- a module that keeps state across stop(), or draws a different document from the same input, fails
- a module that traps is refused for good afterwards: every later call is refused without reaching it, and view() answers nothing rather than an empty document, so the panel can be told (PLG-16, DEV-9)
- the bytes an open takes are returned exactly on close, counted rather than estimated
- the document a module draws passes lumilangcheck.js, and is laid out and hit-tested by uicheck.py
- the host implementation of a capability is held to the capability's own width and says in writing which refusals it reproduces

## note

Measured in a tinylab on 2026-09-02: WAMR 2.4.0 classic interpreter built in
4.0 s from the component in the primary lab's managed_components and installed
as 740 KB; a second lab finds it ready in 0.02 s. The suite takes 1.4 s over
the two modules in the tree, against about 50 s for one emulator boot.
`calc.wasm` (8,547 B) costs 22,816 B to open and 29,496 B with its document
held; `add.wasm` (78 B) costs 12,952 B; both return every byte on close. Not
established: the board. The host has the same interpreter but not the same
allocator, word size or the single worker thread IDF forces, so a deadlock
there and fragmentation at 600 KB of heap remain the emulator's to find; the
RAM figures are comparable to the device's only in shape.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
