# Contributing

## Build and try it

[DEVELOPING.md](DEVELOPING.md) has the ways to run the panel or one screen on your own computer, from a fresh clone, and says
when you need ESP-IDF.

## Sign the CLA

Each commit author signs the [contributor licence agreement](CLA.md) once per
repository: comment `I have read the CLA Document and I hereby sign the CLA` on
your pull request. The check `Every author has signed the CLA` then passes;
comment `recheck` to run it again. If your employer may hold rights in your
work, they sign the entity version, [CLA-entity.md](CLA-entity.md); open an
issue to arrange it.

## Pull requests

- Branch from `main`, one change per pull request, titled as a short expression.
- The register comes first: an entry in `requirements.yml`, then code with
  `@req <ID>` markers (`python3 tools/reqtrace.py check`).
- `git config core.hooksPath .githooks` runs the fast checks before a push; CI
  (`build`) runs the rest, and `main` takes only a pull request whose required
  checks pass.
- A squash merge takes the pull request title alone, but GitHub adds a
  `Co-authored-by` line for every commit author other than the merging account,
  and the commit rule (CI-46) refuses that. Commit with the address GitHub
  credits the merge to: `git config user.email` set to the same address as the
  merge commit your account makes on `main` (`git log -1 --format=%ae origin/main`
  after one of your merges).

## Flash size until the size report is back

The size report job (CAP-9), and with it the flash cap check (CI-53), is left out of this repository's CI for now: it
reads the merge gate's private tool. The maintainer approved this on 2026-12-27. Until it is back, a change that adds
or changes firmware code merges only with a lab size measurement in its findings comment: flash per chip, base and
head sha, against the cap in benchmarks/flash-cap.json.

## Agents

Read [CLAUDE.md](CLAUDE.md) first.
