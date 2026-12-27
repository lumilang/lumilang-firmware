# SEC-6 — Every third-party dependency is declared where a scanner can read it

## need

SEC-5 says to take the dependency. That is worth nothing to security unless something outside this tree can see we did. A dependency's name and version are the join key to an advisory database, a scanner, a bot that opens pull requests, and the join happens only if they sit in a manifest, lockfile or SBOM in machine-readable form. One pinned in a comment, copied into a components directory or fetched by a Dockerfile shell line is invisible to all of them.

This tree has the failure in miniature: pinned versions are scattered across an `idf_component.yml`, a lab template's shell variable and a workflow step that reads them back with sed. The CI job "Which versions this tier is built from" proves they are discoverable by us, not by anything else. A third-party component, vendored or forked, must state what it is and its version where a scanner reads it.

## accepts

- every third-party dependency, fetched or vendored, appears in a machine-readable manifest with a name and a resolved version
- `dependencies.yml` at the root answers, with a source and licence, for every external thing the tracked tree names: components, pins, submodules, packages, actions, images, downloads, ESP-IDF components, copied code and committed binaries; versions stay in their native files; in a Python script only a command written out as a literal is read
- `depinventory.py check`, in CI's `validate` job and the pre-push hook, fails on an unlisted reference, an entry nothing names, a missing source or licence, a floating reference `tools/dependency-floating-baseline.txt` does not hold, and a key of the manifest or a pin file that no rule reads; `selftest` shows each caught
- `depinventory.py built <build directory>` fails on a registry component a build resolved that has no entry
- the manifest holds only `fixed` or `not-reached` advisory verdicts, each with a reason, a date and the version judged, and none on a version that can move without its text changing
- a scanner run against the repository with no knowledge of this tree's layout enumerates those dependencies
- a vendored or forked component records its upstream identity and the version it was taken from
- a dependency whose version is pinned in more than one place has one of them named as the source, and the others derived from it
