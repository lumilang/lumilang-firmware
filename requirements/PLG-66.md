# PLG-66 — Asyncify is for waiting and nothing else

## need

PLG-64 built the mechanism. Nothing says where it stops, and work that cannot
be judged against a boundary can only be added to.

**"It can suspend a module mid-call" invites uses it cannot serve.** Suspension
resembles concurrency, preemption, and a general way of getting control back
from a module. It is none of them, and each is a real problem with an answer
somewhere else — PLG-9 and PLG-31 for what runs alongside what, PLG-67 for a
module that will not stop. Adjacency is not a reason to move a problem here.

A change that needs one of the *not* clauses below to stop being true is not a
change to asyncify. It is a different mechanism and it needs its own entry.

## accepts

- a module with a blocking verb suspends and resumes with a result **identical**
  to the same code through the same call sites with the verb answering;
  `same: true` is the assertion and a suspension count is not (PLG-64)
- the UI task is not held for the wait, and a bound on in-module time is asserted wherever the suspension is exercised. Measured at 28 ms in-module across a 3,167 ms wait (#506's `@@ASYNCIFYLIVE`, esp32c3 under QEMU)
- **nothing asserts a ceiling** — `plugin/test/test_qemu.py` checks only that the suspended instance answered, so a regression to seconds leaves the case green. This is the one accept not met today
- the plugin's own C is unchanged, and **no plugin's `CMakeLists.txt` contains
  an asyncify flag** (PLG-64)
- a module built wrong is refused at build time rather than found at run time
  (the build tier's check for a missing `wasm-opt`; PLG-65's gate for the rest). PLG-64's
  run-time refusal is the second layer and stays
- the cost stays linear in blocking call sites and bounded at PLG-64's measured
  slope (PLG-64's study). The linearity is the claim — a cost that
  stops being linear in call sites means the scope derivation has stopped
  working
- **not runaway compute.** It yields only at instrumented call sites — the
  transitive callers of a blocking import — so a loop making no host call has no
  suspend point in it at all. A CPU bound is PLG-67's
- **not concurrency.** One interpreter and one shared `exec_env`: two modules
  still never execute simultaneously, and a suspended module is not a second
  running one. Suspension is not parallelism
- **not preemption.** It is cooperative, synthesised at build time, because a
  sandboxed module may not have a FreeRTOS task of its own. The suspension
  happens at a point the build instrumented, not at a moment a scheduler chose
- **not a general safety mechanism.** It addresses waiting. A trap while
  suspended, a leak, a runaway loop, a module that lies about its imports are
  each answered elsewhere or not answered yet, and none of them becomes
  asyncify's by being near it

## note

No code changed under this entry; the anchor accepts trace to PLG-64 and the build tier's wasm-opt check. What the build-time gate may enforce is PLG-65's own constraint, not
this entry's — this one bounds what the mechanism is for.

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
