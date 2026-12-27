# PLAB-27 — The pre-push gate runs a declared one-minute set in a lab, names the rest as CI's, and refuses without a tool

## need

The pre-push hook graded whatever subset the machine could run and printed the
rest as `SKIP`, which reads as a pass: on 2026-09-19 a lab without `lizard` or
`ruff` printed "all local checks passed", and display-fleet#692 went red on
five CI contexts. A gate that quietly grades a subset cannot say which, so
green means nothing. Refusing is tolerable only where the gate can run, which
is a lab; the orchestrator pod has no compiler and cannot push.

A passing gate is also worth what it graded. CI builds the merge of the head
into main, and the gate graded the head alone, so two branches green apart and
red together passed; and it ran a hand-kept 34 of CI's roughly 80 steps. But a
full gate costs about ten minutes a push, paid twice for one answer.

## accepts

- every step the declared set names is a step of build.yml, and the gate asks ci_changes for CI's class in the arguments it takes; a rename of either fails `localgate.py selftest` in CI rather than the hook on the next push
- `.githooks/pre-push` contains no branch that reports a check as skipped, absent or not covered locally; a missing tool ends the push non-zero, all named at once, pointing at a lab
- a freshly created lab of either tier runs every step of the hook to a real pass or a real failure, established by running the battery and reading each step's own exit code
- each shared seed cache's ready marker records the specification it installed, so a changed list re-runs the install; a gate cache miss copies the check-tool volume's `node_modules` for the lockfile, a lacking key named; a fresh lab stands on `origin`'s tip
- the gate grades the commit CI builds, a pushed commit merged into origin's main as fetched at push time, so a branch green alone and red with main is refused with the merge's failing line; one that does not merge is refused naming the files, and so is a push made while main cannot be fetched
- a hand `git push origin other` grades `other`, not whatever is checked out
- the hook runs the declared set (`DECLARED` in `tools/localgate.py`: ruff, cibudget, complexcheck, commentcheck, namecheck, copycheck, failopencheck, reqtrace, treecheck, reqidcheck) in the tree CI builds, then the host-test steps of `logic` and `validate` whose script names a file the diff changes or its `test_` twin, each started only within the gate's 50 s
- every other step is printed `LEFT TO CI` with its job, and a step stopped or never started for time is printed so too, never as a pass; a stage past its hard limit, or killed by a signal, refuses the push by name; `selftest` shows each outcome
- `python3 tools/localgate.py` without `--declared` still runs every `run:` step of CI's `logic` and `validate` jobs in CI's order, with the class and not-affected exceptions (CI takes neither and runs every step); `--list` says which steps run, with the reason; its lanes write no shared git config and give steps the starting branch as `CI_HEAD_REF`
- the gate prints each step as one block in plan order, a PASS line with its seconds and CPU or a FAIL line with all its output, never interleaved; a repeated script is named, not run twice
- `selftest` shows a diff outside a group's reads is not affected, one inside runs, and build.yml, the hook or an unreadable diff run every step
- the example steps get CI's own base sha, so `check_examples.py --changed` runs the representative examples and those the diff changes, as CI does
- the gate runs only the check groups CI's class of the diff runs (`tools/ci_changes.py classify`), naming the rest NOT IN CLASS; no base, an unreadable diff or a change to the gate itself runs every group
- each heavy LumiLang step (pack, documentation site, language server, XML form, formatter, lumilangcheck's corpus) is NOT AFFECTED unless the diff touches its own reads, traced from file access times
- `tools/ci_reads.py` and `tools/complexcheck.py` return the same results with their per-file caches as without, `ci_reads.py` in a sixth of the time
- (C) in a tinylab the hook grades a push in 60 s at p90, a typical change and a large one each measured in the pull request that changes the gate

## note

Decided 2026-10-14: the gate runs a declared set, the lint and register
ratchets (under a minute, catching what reached CI most often: the
allocated-id clash, copycheck, complexity), then the host tests the diff names
while the minute lasts, and names every other step as CI's. That is no skip: CI runs each on the same merge and the gate prints it by name. Once CI answers within four minutes (CI-37), a red the
gate missed costs one CI cycle. Reopen if the declared set lets a class of
failure through to CI repeatedly.
