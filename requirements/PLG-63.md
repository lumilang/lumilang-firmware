# PLG-63 — A module's imports are what its plugin publishes, and a build refuses anything else

## need

PLG-12 makes the import list the interface and permission model, and nothing
asserted it. A module takes reach with one source attribute (`import_module`,
`import_name`): no `#include` for `test_boundaries.py`, no manifest entry, no
`wasm-ld` objection. A module can ship asking for a name its plugin never
publishes; whether that is dead or live depends on the rest of the image,
since `cap_wasm_host()` replaces the published table.

The signal is the module's own import section, which is its reach, not a claim
about it. `plugin/wasmcheck.py` already decodes it on every module build and
threw the names away; this reads them against the plugin's published table, so
no new schema field is needed and it can land while display-fleet#482 is open.
The rule is exact for a module and its own plugin, which a build can see, and
what it refuses, a name nothing published, is wrong under every answer to
#482.

## accepts

- every function a module imports is a name its own plugin's shim publishes, or `cap_wasm_text`, which the runtime adds to every table whether a shim names it or not
- every name the shim's table publishes is a name the module imports; a granted entry nobody calls is reach nobody meant to renew, refused the way a stale `uses` exception is
- a name a capability owns is reported as that capability's, so the failure names the `requires` entry and the `CAP_..._WASM_HOSTS` line that would make it legal rather than only saying no
- a table that concatenates a capability's entries belongs to a plugin whose manifest requires that capability; the macro resolves through the same `wasm_header` field PLG-62 added, so a capability's verbs are named in one place
- a shim table this cannot parse, or a capability macro nothing defines, refuses the module rather than passing it — a shape nobody taught the checker is a gap, and a gap that passes is worse than no check
- the check runs where the module is made, so it needs no manifest field saying a plugin is WASM-hosted and no toolchain beyond the one that built the module; `harness.py conform` runs it over the whole tree in CI
- both places a module is made are covered: every plugin that builds a standalone module carries the check on its build line, and `plugc.py bundle` runs it over the union of its members, the case that needs it most because a bundle's published table is whichever member registered last
- the bundle path is fixed, not recorded: `plugc.py bundle` linked with no `--max-memory` and none of the three aux exports, so every bundle got its whole 64 KiB page; it now links with the flags every standalone module uses
- a module plugin whose build line does not carry the check fails the conformance suite, beside the register-completeness rule that is already there; the coverage is enforced rather than asserted
- the inputs the check reads are the build's dependencies, so dropping an entry from a shim's table re-runs it rather than leaving a stale pass behind until the next clean build
- each rule is broken and confirmed caught by `wasmcheck.py selftest`, against modules assembled byte by byte — including the memory rules, which had no selftest before, inputs clang will not emit, and every refusal branch, since a refusal that arrives as a traceback is one nobody can act on

Obsolete since 2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
