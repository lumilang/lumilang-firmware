# LAB-20 — A tool's reported status must reflect what actually happened, not just its printed text

## need

`panel/tools/espsim.py`'s `cmd_send` has no `sys.exit()` of its own —
whether the firmware replies, replies `@@ERR`, or never replies, the
process exits 0. Only the printed text distinguishes the three, and only
for prefixes on a hand-maintained allowlist. `tools/heaptrace.py`'s own
code comment documents a real incident this caused: a refused heap-trace
re-arm was silently read as a successful one because nothing checked
`send`'s exit code, so it bypasses `cmd_send`'s printed output entirely
and reads `serial.log` directly instead. The same shape has already cost
two verbs by name — `MEM`/`HEALTH`, then `HEAPTRACE` (fixed live, PR #534,
the tool-suite hang audit, §3.1) — each found and patched one
at a time. The exit code itself has never been fixed, because nothing
asserts it should carry the signal at all.

## accepts

- `espsim send <verb>` against a running QEMU boot, for a verb the
  firmware does not answer, exits 0 — checked live, confirming the exit
  code carries no reply-success signal today (matches
  the tool-suite hang audit, §3.2). Known unmet: a caller
  gating on `$?` cannot distinguish "replied" from "no reply" from
  "replied `@@ERR`" until this changes.
- `panel/tools/espsim.py`'s `cmd_send` defines no exit code branch on
  reply outcome — checked by reading the function; a change that adds
  one should be read as closing this entry, not as an unrelated diff.

## note

Raised 2026-09-12 from the tool-suite hang audit, §3.2, the
same session that fixed the one-verb instance of this bug (`HEAPTRACE`,
PR #534, open). Not fixed here — an exit-code contract touches every
caller that currently reads `send`'s printed text instead (`tools/
heaptrace.py`'s own workaround being proof one exists), and is its own
change. This entry keeps the gap checked rather than merely known.
