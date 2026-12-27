# REG-15 — The public firmware repository holds nothing private in its files or its history, and one manifest decides every path

## need

The panel firmware becomes a public repository. Lab and cluster
infrastructure, agent rules, research, decisions and measurement records stay private. A file that lands without
a decision on where it belongs, or a public file that names a private host, a real device or a word the project
never writes, would be published unnoticed. A file that was removed later is still in the
history, and a published history cannot be taken back.

## accepts

- `tools/publish-manifest.yml` classifies paths as public or private; `python3 tools/publishcheck.py classify` fails on a
  tracked path that no pattern matches, or that public and private patterns of equal length both claim
- `publishcheck.py assemble OUT` writes the public tree of a commit as a one-commit repository whose `.gitmodules` keeps
  only the manifest's public submodules
- `publishcheck.py scan OUT` fails on a path outside the manifest, a private submodule, a symlink to a private or missing
  path, a secret gitleaks finds, a development or cluster host, a real device MAC address, and the words the project
  never writes, matched by hash so that no file names them; until `ENFORCING` is set it reports and exits 0
- `publishcheck.py build OUT` checks the public tree's register, builds the esp32c3-4mb, esp32s3 and esp32p4 images and
  runs the host tests with no private submodule and no secret
- `publishcheck.py selftest` plants each kind of finding and shows the check catches it; CI `logic` runs selftest,
  classify, assemble and scan on every pull request
- the same scan passes on every file version, commit message, author, tag and branch that can be fetched from the repository before it is made public, and an independent check of that exact commit finds nothing: NOT HELD
- `.gitmodules` of the published commit names public repositories only: NOT HELD
- the firmware repository holds no installer page, no probe and no board descriptions, and its releases carry panel images only: NOT HELD, planned; whether they go to one repository or several is open
- a fresh clone without a login fetches every submodule and builds one image per chip: NOT HELD

## note

Not published yet. Open: the form of the first public commit, and so whether `assemble` stays.
