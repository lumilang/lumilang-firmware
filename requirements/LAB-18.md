# LAB-18 — A host or QEMU pass is traceable to what it actually exercised, not assumed

## need

An earlier rule set the expectation that what a tool claims to do and what it does must match, checked by running it. Three findings from the tool-suite hang audit (2026-09-12) are the same failure one level up, in what a passing run claims about itself. `plugin/host/harness.py test` counts only checks that ran: `samsung-tv`'s two self-guarded tests (display-fleet#490) printed `(skipped: ...)` and asserted nothing, yet "71 checks, 0 failures" read the same either way. `plugin/test/test_qemu.py`'s `sh()` runs builds with `timeout=2400`, so a four-minute build and one wedged for 40 minutes look identical; only the bound is checkable, not a heartbeat. And a tinylab's claim about its tools is a property of one node's cache age (display-fleet#536): `tiny-template.yml` gates its cache on `[ -f .ready ]` alone, so a fix landed in git can be absent from a node. "Confirmed on a tinylab" is not a stable fact about the tree.

## accepts

- a host test that cannot run calls `hp_skip(reason)`: its suite's tally reads `N checks, M failures, K skipped`, and `harness.py test`'s closing line counts every skip as `SKIPPED, not passed` and names each reason (#490) — checked live by `plugin/test/test_tier_equiv.py` on `harness.py test samsung-tv`, whose two guarded tests must appear as `2 skipped`.
- `test_qemu.py`'s build phase carries a stated, source-readable ceiling (`timeout=2400` in `sh()`) and no heartbeat — checked by reading `plugin/test/test_qemu.py` directly, so a silent change to either fact is caught rather than re-discovered mid-incident.
- the wasi-sdk and Binaryen versions CI and labs build with are stated once in this repository, in `tools/wasmsim/deps/`, each with its checksum

## note

Raised 2026-09-12 from the tool-suite hang audit (Phase 1 of a
two-phase task; this is Phase 2). None of the three gaps was fixed here —
#490 (since closed by `hp_skip`) and #536 are their own issues with their own scope, and the
2400s/no-heartbeat shape of `test_qemu.py` is a larger, separate change per
the audit's own recommendation. This entry only makes the current state a
checked fact instead of a re-discoverable one: a future fix to any of the
three should be read against this entry's `accepts` lines and land as an
update to them, not silently.
