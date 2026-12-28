# PLAB-40 — The specs submodule is never fetched by a default clone, lab, seed or CI run, and one command fetches a single board's files

## need

Third-party board documents (PDFs, layouts, 3D files) live in the private specs repository, pinned here as the submodule `specs/`. They are large and licensed by their vendors, so nothing that clones, labs,
seeds or CI-checks this repository may fetch them unless somebody asks for one board. A tool that walks
`.gitmodules` must not mistake the missing checkout for a broken one.

## accepts

- `.gitmodules` marks `specs` with `update = none` and `shallow = true`; after a fresh `git clone` and after `git submodule update --init` with and without `--recursive`, `git submodule status` shows it uninitialised and no `specs/` file exists
- `.githooks/post-checkout` and `.githooks/pre-push`, `tools/localgate.py`, `tools/pinstale.py` (default list), `labctl` (`pull`, `push`, `close`, status line), `lab-seedgit` and the seed publisher skip a submodule marked `update = none` by reading `.gitmodules`, never by its name; `labctl_submodule_test.sh` shows a pull and a push through a lab whose opt-in pin is on no reachable remote
- `tools/subpin.py` leaves a moved `update = none` pointer to `tools/prgate.py`'s submodules verdict, which asks its origin with the operator's token; the selftest shows the skip failing when removed
- `tools/specs_fetch.sh BOARD_ID` checks the module out shallow and pulls the LFS objects of `boards/*/BOARD_ID/` only
- CI's checkouts and `.github/actions/submodules` fetch nothing for it: the run's submodule step lists no `specs` clone

## note

The maintainer decided on 2026-10-19 that the specs repository is a private submodule that labs and CI do not pull by
default. `GIT_LFS_SKIP_SMUDGE=1` also keeps a clone free of LFS objects.
