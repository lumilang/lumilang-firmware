# PLG-67 — A module that will not return is stopped, and the panel keeps rendering

## need

A plugin module is untrusted code that arrives over the air (PLG-46, PLG-50).
The sandbox denies it a task on purpose, but **denying it a task also removed
the preemption that makes a runaway loop survivable on this silicon, and
nothing replaced it.** A normal ESP32 application gets that free (its own
task, the task watchdog). `cap_wasm` is single-threaded (one shared
`exec_env`, one worker), so a module looping with no host call stalls the
interpreter, every other module and the UI task until a reset. `cap_wasm.c`
has no instruction budget, timeout, watchdog hook or `wasm_runtime_terminate`
call (display-fleet#511).

**It is worse than a stall because of how it looks.** The control channel
still answers, so the board reports itself alive while the panel is dead
(display-fleet#505, PLG-62). This is a property of the runtime, required of a
native set too; what changed is that modules now arrive from outside.

## accepts

- a module that runs beyond a stated bound without returning is stopped, and
  the panel keeps rendering through it
- **the mechanism does not depend on the module cooperating.** The case it
  exists for is a module that makes no host call at all, so it cannot rest on a
  yield point the module reaches, an import it invokes, or anything the module's
  own code has to do
- the bound is a number, stated and measured on the tier that runs it — not
  "eventually", and not a watchdog timeout that happens to fire
- the board says which module exceeded the bound rather than recovering
  silently: a recovery nobody can attribute is one that happens again
- a legitimately long computation — a parser, a layout pass — is either
  distinguishable from a runaway one, or the bound is chosen so that no real
  plugin reaches it. Whichever of the two it is, is stated, with the measurement
  it rests on
- the panel's own frame cadence is measured either side of the bound firing, so
  "keeps rendering" is a figure rather than an impression

## note

Where this belongs is decided; what it does when it fires is not. It is not a
`wasmcheck` matter: a static gate cannot see a trip count. It belongs where
the interpreter is (WAMR's `wasm_runtime_terminate` and instruction-budget
hook), and the worker stuck inside the interpreter cannot time itself, so the
caller must be another thread: the task blocked in `on_worker()`'s
`xSemaphoreTake(s_done, portMAX_DELAY)`, which knows a call is in flight and
for how long, or WAMR's metering hook, the only thing that can count. Open: a
bound that fires need not kill the module; for one that calls out,
`cap_wasm_suspend()` (PLG-64) could unwind it and let the host resume, report
or close it. That helps only a module that calls out; the one this entry
exists for does not. Instructions or wall-clock, per call or per tick, is also
open. display-fleet#511 tracks the work; no code changed under this entry.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
