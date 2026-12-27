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

## CI and secrets

These two rules were decided by the maintainer on 2026-12-27.
- Only the firmware has to be buildable by others. Anyone with a fresh clone and no secret can build and test it. A
  workflow that needs a secret may exist for this repository's own use, and it uses the read-only one.
- A workflow that uses a secret is skipped, not red, on a fork's pull request and for outsiders. It never runs a
  stranger's code with a secret: no `pull_request_target` that checks out pull-request code. Setting a secret on a
  repository is the maintainer's step.

## Agents

The rules above and in [DEVELOPING.md](DEVELOPING.md) apply to agents too.
