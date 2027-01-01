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
- A change to what the panel and a home, a server or a design say to each other works with the last release of the other
  side, both ways: [the rule](https://github.com/lumilang/lumilang-interfaces/blob/main/contracts/README.md). Panels update
  themselves, so the usual case is this firmware with an older Home Assistant integration. The pull request says in one line
  what was tried (`Tried with: …`).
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

## CI and secrets

These two rules were decided by the maintainer on 2026-12-27.
- Only the firmware has to be buildable by others. Anyone with a fresh clone and no secret can build and test it. A
  workflow that needs a secret may exist for this repository's own use, and it uses the read-only one.
- A workflow that uses a secret is skipped, not red, on a fork's pull request and for outsiders. It never runs a
  stranger's code with a secret: no `pull_request_target` that checks out pull-request code. Setting a secret on a
  repository is the maintainer's step.

## Agents

The rules above and in [DEVELOPING.md](DEVELOPING.md) apply to agents too.
