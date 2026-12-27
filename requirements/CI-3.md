# CI-3 — Software is tested, and the test runs without being asked

## need

A build that compiles says the syntax was acceptable, not that the thing
works. This tree has produced two failures a compiler could not catch: a
plugin set that searched the multicast group after being handed a mock's
address , and a whole application that built for months on one machine because
it was never in the repository.

So code that ships carries a test that would fail if it stopped working, and
that test runs in CI on every push rather than when someone remembers; a test
invoked by hand is documentation of an intention. It asserts an outcome, not
that a function was called. And a capability that cannot be tested says so in
the register, next to what it does cover (LAB-11 and NET-4 show how), because
an untested path recorded as untested is a known risk.

## accepts

- every push runs the suite; no test needs a human to invoke it
- a change that breaks behaviour fails CI, not review
- tests assert outcomes, not that code ran
- what a suite cannot reach is written down where the capability is described
- `tools/wasmsim/wasmsim.py check` holds the host and wasm32 logs equal except a pool-budget line's byte and percent figures, which word size moves by design (CAP-1); the verdict and the widget and node counts still compare (`tools/wasmsim/test_word_size.py`)
- `wasmsim.py check` and `poolsweep.py` run the wasm32 module on node (`tools/wasmsim/wasmrun.mjs`), with real files and only the `LUMILANG_*` environment; a module that cannot load exits 2 and a trap 70, so neither passes as a render

## note

The probe's logic, the board data, the recorded runs, the LumiLang documents and
the requirement trace run on every push; the emulator suites do not, as
`plugin/test/test_qemu.py` needs QEMU and a display no GitHub-hosted runner
here has. Worse since 2026-09-04, deliberately: `waveshare-ui/` was deleted
with `smoke`, `netsmoke`, the `espsim` verbs they used (`origin`, `net`,
`dns`, `payload`, `fetch`, `expect-color`) and the `ssdpmock` responders, so
the pixel-reading assertion has no implementation and the emulator's network
and SSDP paths are exercised by nothing (LAB-11). Twelve plugins and
seven capabilities carry no test file (counted 2026-09-01; PLG-20).
 Reopen when the emulator
suites run on a push.
