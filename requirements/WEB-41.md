# WEB-41 — Every gate on the probe, page and fleet API chain is shown to fail on a mistake that happened there

## need

The chain from the probe's console through the page to the fleet API changed several times a day, and its gates were
never shown able to fail. When each was put back on purpose, four mistakes of the kind that cost days (a MAC sent by the
page, a decay run or withheld for the wrong client, pins skipped by the package) passed every gate. A gate that cannot
be shown red is not a gate.

## accepts

- each real past mistake of the chain (a field or line type dropped or renamed, negative decay codes, a wrong record version, the strap rule, a MAC sent, identify refused, no hello, an unknown key, a skipped probe step, the decay asked wrongly) is put back into a temporary copy of the tree, and a named gate goes red
- a mutant no gate catches, and an edit whose source has moved, each fail `tools/chain_mutants.py run`, shown by its selftest
- `tools/chain_mutants.py run` runs in a lab or CI job without the opt-in `specs` submodule: a submodule not checked out is named and left out of the copies, never fetched, shown by its selftest
- in a checkout without the private setup service the tool runs with `--without-service`: it names the mutants only that service can catch and leaves them to `tools/private_checks.sh`, which runs every one against the service's source; its selftest shows that no other mutant or gate is left out
- the mutants a gate under five seconds catches run on a pull request that touches the chain; the rest run on each push of main that publishes and nightly, in a job of their own beside the publish, and neither waits for the other
