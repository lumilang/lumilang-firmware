# REG-6 — A region that burned us on glass and nowhere else carries a marker, and a fix confirmed not to work is reverted, not layered

## need

`glass:` says a claim was checked on a board and `HARDWARE_ONLY` names files
no lab compiles; both look forward. Neither marks code that has already burned
someone on glass after every tier below said it was fine, so the next person
touching it has no warning. Three cases on the one board: samsung-tv read the
TV's reply into a 1,024-byte buffer while the real set answers 1,276 bytes
(its hand-typed test double never grew with the device); plugin-manager kept
the previous catalogue's rows tappable after a failed refetch; and four
believed fixes of UI-18's rotation were green on every tier while the glass
still showed the fault. The shape is common: it looked done, and only a real
board could say otherwise. A fix confirmed not to work, with no other benefit,
is reverted, not left under the next attempt (one the settings sheet also
uses, like plug_refresh(NULL), stays).

## accepts

- a `@glass-hazard <ID>: <reason>` or `@glass-hazard <ID> prior:#N,...: <reason>` comment, or an `@glass-hazard <ID> begin ...`/`@glass-hazard end` region, marks code with a confirmed history of a bug that reached `main` or a shipped image and was caught or confirmed only by real-hardware testing, never first by an automated tier
- `<ID>` is an existing requirement id, resolvable in `requirements.yml` the same way an `@req` marker's id must resolve; a marker naming an id that does not exist is reported
- `prior:` is optional; when present it is a comma-separated list of `#`-prefixed PR numbers naming every prior fix attempt that did not resolve the bug, not prose - `tools/hazardcheck.py` parses it structurally rather than a reader having to find the PRs by hand
- `tools/hazardcheck.py list` enumerates every currently-marked hazard in the tree - the file, line, requirement id, prior PRs and reason - grouped so a person can read the whole hazard-map in one command
- `tools/hazardcheck.py check` fails when a marker's id does not resolve, a `prior:` entry is not a well-formed `#`-prefixed number, or a `begin` region has no matching `end` (or an `end` has no matching `begin`); passes on a clean tree
- `tools/hazardcheck.py touched <base>` reads the diff against `<base>` and names every `@glass-hazard` region the diff's changed lines fall inside, so a pull request touching known-glass-fragile code carries a visible, named signal rather than relying on a reviewer's memory
- `tools/hazardcheck.py selftest` builds scratch fixtures - not the real tree - and proves `check` actually catches each failure mode above (unresolvable id, malformed `prior:`, unterminated region) as well as passing a well-formed marker, and proves `touched` finds a hazard a diff's changed lines actually cross and stays silent on one they do not
- `samsung_tv.c`'s `tv_info()`, `plugin_manager.c`'s `fetch_job()`/`tick()`, and UI-18's live-apply rotation path (`panel_rotation.c`'s `panel_orient_apply()` and `ui_settings.c`'s rotation handler) each carry a marker citing the real incident above
- a prior fix confirmed (on the tier that can see the bug) not to have resolved it, and carrying no independently demonstrated benefit of its own, is reverted or cleanly superseded rather than left layered under a later attempt; a prior fix that is confirmed insufficient alone but independently serves another purpose is not reverted on that basis alone

## note

`tools/hazardcheck.py` reuses reqtrace's file walk and register loader and
reads `@glass-hazard` as its own tag, so `reqtrace` commands are unchanged.
`touched` is a visible signal on a PR, not a merge gate: it is not a hard
failure in CI in this first version, and making it block is the next step once
the mechanism has been lived with. A touched hazard needs real-hardware
verification before merge (a board boot, a captured log, a photo of the
glass). UI-18 is retagged if its open re-investigation lands a glass-confirmed
fix; until then the marker stays, because "still broken after four attempts,
each believed sufficient" is the pattern this exists to show. Reopen to make
`touched` block CI.
