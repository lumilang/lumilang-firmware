# PLG-62 — A capability reaches a WASM-hosted plugin through a table the capability owns, and more than one of them fits in a module

## need

The maintainer decided on 2026-09-11 that all plugins run in WAMR, not most. In the
way: no capability is reachable from a hosted module. The import table has two
entries, and 42 distinct capability call sites in the plugin tree cannot be
reached.

Two problems follow. The translation from a capability's C functions to the
import shapes would be hand-rolled in each shim, N copies drifting
independently, which PLG-3 exists to prevent. And a module cannot be given the
imports of two capabilities at once without one shim writing the union. So the
translation lives with the capability, in a header beside its own, and
composes by concatenation into a flat table a reader and a test can count.
Verbs, not capabilities, sort into imports: a verb that only computes is one;
a verb that drives the core from the worker thread, or starts a network
client, is not.

## accepts

- a capability makes itself reachable from a hosted module by shipping a header beside its own that holds its WASM-facing host functions and an initializer naming them; the header is `static inline` and adds no build dependency, so an image composed with that capability and without `wasm` is unchanged
- a capability's entries concatenate into a host's own table without being rewritten at the shim, and the table remains a flat array of concrete named entries a reader can follow; a second capability is a second line of the same shape, which is the property the mechanism is for and which stays unevidenced until a second capability ships one
- the table's soft ceiling is published, not prose: a build-time check names a count crossed by concatenation and which capability contributed how much, before any board is involved, as a warning and not a refusal, since `cap_wasm_host()` sizes its table to what is asked for (2026-09-13)
- what a capability publishes for modules belongs to that capability in the boundary check too: `requires` grants it and the resolver sees the ask, rather than each consumer writing an exception into `uses`
- `time` is wired: `cap_time_state` as a status query and two named `strftime` reads as buffer fills, with the format baked into each verb rather than sent in by the module
- `cap_time_sync()` is deliberately not an import, and the shim makes the call from `init()` on the ordinary task; a verb that starts a network client is sorted out of the table by the same rule that puts the other three in it
- a real plugin — not a probe — is composed into a set, hosted under WAMR, and calls the capability through those imports on every tick; it is a port of an existing plugin whose logic and whose LumiLang document are that plugin's own, read at build time rather than copied, so the two cannot drift into different plugins
- the port boots in QEMU and the panel shows the ported plugin's screen: the same widgets the native plugin's own case asserts, and a state document the module assembled inside the sandbox out of what the imports answered
- the flash and RAM figures for the port state which delivery mode they cover (PLG-60); the hosted mode's RAM cost is read either side of the module's open and of its close rather than estimated, and states the costs the bracket does not see
- a later `cap_wasm_host()` takes the earlier table out of the runtime before freeing it: no freed table stays registered, and a module importing a name only an earlier table carried does not link (`plugin/test/test_cap_wasm_dynamic_hosts.py`, the device's `cap_wasm.c` over the real interpreter, in CI)
- what the mechanism does **not** fix is recorded by a booted case rather than by prose: `cap_wasm_host()` still replaces the published table rather than composing one, so two WASM-hosted plugins in one image leave one module's imports unresolved

## note

The table has no compile-time ceiling: it is allocated per call at `(n+1) * 16` bytes, past 64 one warning is
logged and the build-time check warns, nothing refuses. Host-tier mirrors
behave the same, so a table that passes on the device passes on every tier.
Decided: `cap_keep`'s `get` fits none of PLG-38's five shapes and is not wired
here. Still open (the last accepts line): `cap_wasm_host()` replaces the
published table rather than composing one, so two WASM-hosted plugins in one
image leave one's imports unresolved. Reopen when tables become per app.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
