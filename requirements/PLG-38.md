# PLG-38 — A WASM-hosted plugin can reach a capability, not just plug_refresh and plug_home

## need

A WASM-hosted module reaches only two host functions: the host published two
call shapes, so no import could hand a value back. A capability answers with a
status, a handle or a document, so a module declaring `requires: [time, tcp,
https, ...]` reached none of them.

The fix is more shapes on the mechanism PLG-12 built, not a new one: an
integer query, a string-in verb returning a status or handle, and a named
buffer fill, each a concrete entry in the same declared table. No pointer into
a module's linear memory outlives the call that received it. A call with no
useful bound (https, websocket) needs a task-owned bridge, so a shim starts
one and polls it from tick() instead of blocking the shared worker, and a
native resource opened for a module is released exactly once when the app is
done or traps.

## accepts

- cap_wasm_host_kind_t carries five values, not two: the existing void-in/void-out and string-in/void-out, plus a void-in/i32-out status query, a string-in/i32-out one-shot verb, and a buffer-out/i32-length read that mirrors cap_wasm_text's own WAMR-checked shape under a name of its own. cap_wasm_host() refuses a sixth kind and more than sixteen entries exactly as it does today, on the device and in its host mirror.
- no pointer into a module's linear memory is retained past the one call that received it, on any of the five shapes; WASM_MEM_ALLOC_WITH_USAGE and the one-way cap_wasm_faulted() latch are unchanged
- a conformance test exercises all three new shapes against a real WAMR instance end to end, and fails to build before cap_wasm_host_kind_t grows them - shown red, then green
- the wasm capability's own REACH stays none: cap_wasm grants no reach by itself, and every one of the new shapes only ever calls whatever attachment a plugin's own shim wired in, which is where that capability's real REACH line already lives
- calculator-wasm's conformance run is unaffected by the wider import table
- the verb design for clock-faces' and samsung-tv's tcp/ssdp/wol/keep calls is written against their real source, not assumed, and a working port of either plugin is explicitly out of scope for this entry
- a task-owned bridge (`cap_wasm_async.h`) exists for a capability call with no useful bound (https, websocket), so a shim can start one and poll it from tick() instead of blocking cap_wasm's shared worker for as long as the far end takes
- wiring the bridge to the real https and websocket functions inside an actual samsung-tv-wasm port is out of scope here
- a native resource a capability opened on a module's behalf (the async bridge's job or a tracked connection) is released exactly once, the moment the app is done: on an ordinary close, and the instant a trap says the module cannot be trusted to, through one shared release path (PLG-16 extended from a screen to a resource)
- a conformance test opens such a resource and traps the module holding it before it asks to close, and sees it released; it was shown red before the tracking existed, then green, and stays in the suite so a later change that reintroduces the leak fails it

## note

Every accepts line met, reproduced 2026-09-12 in a full lab:
`plugin/test/test_wasm_conformance.py` passes wasm-caps-probe,
wasm-caps-resource and calculator-wasm, and clock-face-wasm passes there and
boots under QEMU with the time shapes answering for real. samsung-tv-wasm's
crossing (cap_ws through the async bridge, PLG-64) could not be verified that
day: the lab lacked wasm-opt (a lab regression, display-fleet#554) and
wasmcheck.py rightly refuses an unasyncified module. Neither plugin is in the
published set; a production port is out of scope. Reopen when
samsung-tv-wasm's conformance runs.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
