# PLG-64 — A capability verb that waits suspends the module, not the panel

## need

One interpreter means any in-flight module call stalls every other task, so a
WASM-hosted plugin may not block (display-fleet#486). samsung-tv blocks by
design (a thirty-second pairing wait), and a tick-driven rewrite would cost
about 60% of the port.

Binaryen's `--asyncify` lets a verb that is not ready unwind the module's own
stack into its own memory and be rewound later, with the plugin's C unchanged
(the asyncify cost study): 141 to 281 B per call site and about zero CPU
when nothing suspends, but only if instrumentation is scoped to the callers of
blocking verbs (unscoped: 3.5 times the code). A wrong scope ships a module
that builds, passes `wasmcheck` and answers wrongly, so the author declares
nothing: which verbs wait is written on the verb, which a module reaches is in
its imports, and what the build cannot verify it refuses.

## accepts

- blocking-ness is declared on the capability verb, in the `cap_wasm_host_t` entry that publishes it, by whoever wrote the waiting: a capability in its `wasm_header` (PLG-62), a plugin in its own shim
- the declaration is on the entry and not in a list beside it, so a name cannot come to disagree with the verb it marks; an entry written the way every entry in the tree is written today means "does not wait", so nothing declares the ordinary case
- and it costs no existing entry an edit: ESP-IDF compiles with `-Werror=missing-field-initializers`, so a fourth struct member would be a compile error in every shim in the tree at once — the flag rides on the shape instead
- the build derives `--pass-arg=asyncify-imports@env.<name>` for each blocking verb the module actually imports, from the module's own import section; no plugin's `CMakeLists.txt` contains an asyncify flag
- it is `asyncify-imports` and never `asyncify-onlylist`: every module here links `-Wl,--strip-all`, so an onlylist has no name section to match and `wasm-opt` warns and **exits 0** — a silent no-op — and `imports` derives the caller set rather than trusting a hand-written one
- `asyncify-ignore-indirect` is not passed. The default is correct: asyncify instruments any `call_indirect` caller, and a genuinely indirect blocking call then suspends correctly
- a module importing no blocking verb is left alone, so the step costs bytes only where a verb waits
- a build that has to asyncify and has no `wasm-opt` refuses by name rather than producing a module that never suspends
- a capability verb can start asyncify's unwind from inside the host function that is declining to answer, without the host function ever being handed a `wasm_exec_env_t` — the guardrail `cap_wasm.h` states, kept
- a module built without `--asyncify` makes that refusal loud at run time: the capability says so and the verb answers synchronously, rather than the module silently continuing with a wrong value
- it is demonstrated rather than argued, at two tiers: the conformance suite runs a waiting module through a suspend/rewind cycle on WAMR's classic interpreter on every CI run, and `test_qemu.py` boots one on esp32c3
- the demonstration's assertion is that the suspended run's answer equals the unsuspended run of the same code through the same call sites — not that suspensions were counted, because a mis-scoped asyncify does not trap
- a suspended instance stays callable: another export answers while the module's frames sit unwound, which is the difference between a suspended module and a stalled panel

## note

Not settled (the asyncify cost study): two suspended modules at once
(blocked by the shared import table `twowasm` asserts), a trap while
suspended, and a thirty-second wait end to end (three seconds is what is
booted; nothing resident changes with length). A module with a real
`call_indirect` from wasi-sdk clang cannot load in this WAMR until `wasm-opt`
normalises it; adopting asyncify incidentally lifts that (the build tier's wasm-opt note). The
shared `noinline` await funnel proposed alongside is not built: the spread
between 141 and 281 B sites is about 420 bytes for samsung-tv, against
plumbing every plugin would carry.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
