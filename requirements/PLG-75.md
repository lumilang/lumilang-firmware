# PLG-75 — A WASM-first plugin also builds natively through a shim, for a board that cannot afford WAMR

## need

PLG-12 makes WASM-hosting the plugin architecture, and the direction stated is that almost every plugin should reach it. PLG-1 names the fallback for a board that cannot afford the runtime, composing plugins into the image at build time, but that assumes a plugin written native or a hand-maintained second source (`samsung-tv`/`samsung-tv-wasm` and `calculator`/`calculator-wasm` are today's pairs, and the first has drifted once). With 99% of plugins written WASM-first, each one on a constrained board would need a second hand-written source.

The alternative is a shim: the host-call surface a module calls through (`cap_wasm_host_*_fn`) implemented as direct native calls into `cap_<x>_*` instead of WAMR's trampoline, so one C source compiles to `wasm32` and hosted, or to a native object linked into the image. `calculator` proves this is possible here; this asks for a general mechanism, not now, as no board needing it has been named.

## accepts

- stays `parked` unless and until a specific board tier is named that cannot run WAMR at an acceptable cost (RAM/flash budget measured, not assumed) — this is not the default path for any board that can run the runtime, and does not get built speculatively ahead of that decision
- once triggered, a plugin's native-shim build is source-identical to its WASM build — no second hand-maintained source, no divergence a reviewer has to notice; checked mechanically (a lint/diff/build-both-ways check), not by convention alone
- a natively-shimmed plugin gives up two things `PLG-12`'s WASM hosting provides, and both are named explicitly wherever this ships rather than assumed away: fault isolation (a crash in the plugin can take the panel down, where WAMR traps and continues) and runtime install without a reflash (a natively-shimmed plugin is composed at build time, same as `PLG-1`'s existing fallback)
- related: PLG-1 (the existing build-time fallback), PLG-12 (the WASM-first architecture this extends), the `calculator`/`calculator-wasm` pairing (existing precedent for one source, two build targets)

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
