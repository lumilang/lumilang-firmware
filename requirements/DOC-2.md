# DOC-2 — The lumilang renderer's files are indexed, each with what it owns and what it must not

## need

The renderer is one amalgamation of twenty-odd parts plus its parser and
theme units. Finding where a behaviour lives, or noticing that one file has
grown a second subject, means opening files. An index that nothing holds to
the tree stops being true the first time a file is added, so it has to fail
when it is stale.

## accepts

- `lumilang/engine/CLAUDE.md` has one entry per lumilang file (`lumilang*`, `luminode*`, `lwjson*`, `theme/lumilang_*`, `generated/lumilang_*`) saying what it owns and what it must not; a file carrying several scopes has a line per scope and is marked `mixed: split pending`
- `treecheck check` (CI and the pre-push hook) fails on a lumilang file with no entry, an entry naming a file that is not there, a file with no header comment, and `.inc` entries out of `lumilang.c`'s include order
- an index, an amalgamation root or a lumilang file it cannot find is a failure, not a skip
- `treecheck selftest` breaks each of those ways and confirms each is caught
