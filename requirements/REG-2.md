# REG-2 — Every tree says whether it ships

## need

By 2026-09 the repository had twenty-two top-level directories and no written
answer to which are the product. There are four products (the probe with its
flashing page, the panel, the plugins, the LumiLang format) beside superseded
firmwares, a spike, an experiment and source-less directories; all looked
alike. `projects:` says what a codebase is for, not what reaches a board or
user: `tools/` is four projects' code and none shipped, and `boards/` ships
without code. A rule derived from `code:` gets these wrong.

So each project states in one field whether it ships and why, and a `trees:`
block puts every top-level directory in exactly one of `ships`, `supports`,
`neither`, `unclear`, with evidence. `unclear` is deliberate, since a wrong
`supports` on something dead and a wrong `ships` on an experiment both read as
settled. A `neither` says what must happen before it can go.

## accepts

- a top-level directory in no classification fails a test
- a classification naming a directory that is not in the tree fails a test
- a classification outside the vocabulary, or one with no evidence written behind it, fails a test
- a tree classified as shipping whose every project says it does not ship fails a test
- a tree classified as neither shipped nor needed that does not say what must happen before it goes fails a test
- a project claiming code that is not in the tree, or one that does not say where its code lives, fails a test
- the check is shown able to fail before a pass from it counts: `treecheck selftest` breaks the classification each of those ways and confirms each break is caught
- the counts are printed on every run, so a bucket can only grow deliberately

## note

`tools/treecheck.py` fails when a top-level directory belongs to no
classification and when a classification names a directory that is not there,
so a new stray tree costs an admission in a diff. Two rules bind the halves: a
tree classified `ships` belongs to a project whose `ships:` says yes, and
every `neither` carries a `retire:` line. The `projects:` half is held to the
tree too: `code:` names files `reqtrace check` never opens (a census deleted
three claimed tools and the trace stayed green), so `check` reads every
`code:` path and fails on a missing one; `none yet` is a stated answer, and a
project with no `code:` fails. `selftest` follows `tools/benchcheck.py`:
`check` passed on its first run, as a check asserting nothing also would, so
it breaks the classification each way `accepts` names and confirms each break
is caught. Exit codes are `tools/idfcheck.py`'s.

