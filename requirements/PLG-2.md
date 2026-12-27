# PLG-2 — The plugin contract is small, and grows only on purpose

## need

Integration points do not explode by decision, they explode one
convenience at a time. The contract is four entry points — init, view,
event, stop — and a plugin sees that header and the headers of the
capabilities its manifest declares, and nothing else. A capability
publishes only the functions its own manifest lists, because a capability
that re-exports a library's whole API is not a boundary.

All four statements are machine-checked, so growing the surface costs an
edit to a test's expected number and therefore an admission in a diff.

## accepts

- the entry point count is asserted against a number written in a test
- a plugin identifier in core code fails a test
- a plugin source including a header its manifest did not declare fails a test
- a capability header declaring a function its manifest does not list fails a test

## note

All four checks are checks on linked C: entry points counted in a struct,
includes read out of .c files, capability exports matched against a
manifest. Under PLG-12, which is the main line, a plugin is a module and
none of the four has a counterpart - a module has no includes to police
and no archive to inspect. The equivalent statement is its import list,
which is the same idea in the module world and is checked by nothing
today. That check is one of PLG-12's acceptance lines and it is not
written, so the boundary is currently machine-checked on the fallback
path and unchecked on the main one.
