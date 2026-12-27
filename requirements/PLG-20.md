# PLG-20 — A plugin carries a test, and a plugin with a reference is tested against it

## need

CI-3 says shipped code carries a test that would fail if it stopped working.
On 2026-09-01 no plugin or capability had a test file. The constraint held for
the panel and was never made true of what is added to it, because nothing
checked; nobody checked it. Plugins are the part most likely written quickly
against a device nobody has in the room. Two (sonos-remote, samsung-tv) were
written against captures from a repository with a conformance suite that is
not run. Where a reference disagrees, it is right until shown otherwise.

Two kinds of test: a plugin's own logic is testable on a host
(`test_net_scan.c`), and behaviour that exists only on a panel needs the
emulator (`test_store_loop.sh`); a plugin testable only the second way says
why. Enforcement belongs in `test_boundaries.py`, which reads every manifest
on every push: a plugin with no test and no recorded reason fails there.

## accepts

- every plugin and every capability either has a test that would fail if its behaviour changed, or a recorded reason in the register why it cannot have one
- test_boundaries.py fails a plugin that has neither, so the count cannot silently go back up
- a plugin derived from a reference implementation is run against that reference's own conformance suite, and the result is recorded in its provenance next to what it was derived from
- a plugin's own logic is testable without a board or an emulator, and is tested that way; only behaviour that needs a panel needs the emulator
- a test asserts an outcome the plugin produces, not that a function was reached

## note

Built 2026-09-02, the cheapest half: `.claude/skills/plugin/` states what an
agent does when it creates or changes a plugin, keeping the requirement, a
written expectation of the screen, the test and the recorded mocks moving
together. `calculator` proves the expectation and test half, `sonos-remote`
the recording half. The expectation is prose compared against a render by an
LLM, which catches what structural checks cannot (the first comparison found
the readout at a key digit's size, with lumilangcheck, uicheck and glyphcheck
green). It stays advisory (an LLM is not deterministic); findings graduate
into uicheck rules. Unmet, and the enforcement ones: `test_boundaries.py` does
not fail a plugin with no test (eight are exempt by omission), nothing
requires an EXPECTATION.md for a plugin that draws a screen, and the reference
conformance suite is not run in CI. Start with the two that have references
(captures in `plugin/host/fixtures/sonos-remote/`).

