# PLG-72 — samsung-tv-wasm draws a real screen for each state its own state machine already distinguishes, not one placeholder document for all of them

## need

Before this, view() returned a fixed 512-byte document `draw()` filled
with a single centred label and a static, implementation-facing
subtitle ("samsung-tv's channel, hosted under WAMR") - the same shape
whether the channel had never been touched, was mid-pairing, had just
paired, or had permanently faulted. samsung_tv_wasm.c's own state
machine (`s_running`, `s_want`, `s_broken`) already distinguishes all
of those; nothing on the glass did.

## accepts

- a fresh boot, or a permanently faulted module, draws a status document naming the state in plain words ("Not connected", "Channel unavailable") with no reference to WAMR, asyncify or any other hosting detail
- starting a channel or a key job draws a distinct busy document within the same tick that started it, before the module has been asked anything, naming which job is running
- a settled job draws the status document again - a plain state word, and a note that is the module's own reason where chan.c supplied one, a fixed positive line for a clean success, and never the interpreter's own suspension count
- plugin/plugins/samsung-tv-wasm/test_samsung_tv_wasm*.c cover all of the above at the host tier; lumilang/TOUCH.md has nothing to grade here, since neither document carries a touch target

## note

Scoped to the states chan.c's own channel and key jobs already produce
without a new capability: idle, busy, and every settled outcome
(paired, not paired, key sent, key not sent, channel unavailable). The
interactive remote (samsung-tv's own key grid, wired to real button
widgets) and the installed-apps launcher both need capabilities this
module does not import yet (a keypad's worth of `send_key` wiring, and
cap_https_wasm.h's app catalogue) and are not here.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
