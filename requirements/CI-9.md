# CI-9 — A pull request runs only the checks its change can break; one scheduled run checks everything

## need

A pull request ran every gated job whatever it changed: the same ESP-IDF
rebuilds, host renders and Android fetch for a one-line prose edit as for the
renderer. With several projects in one repository, CI must build and test only
what a change can break, while a build on main covers everything, and that
must not cost coverage: a path nobody has classified runs everything.

Each expensive job reads its own set of paths, which `tools/ci_reads.py`
re-reads from the workflow on every change. A change has a class (prose,
requirement, document, lumilang, firmware, tooling, pointer, else full) naming
the check groups and jobs it runs. What a narrow run cannot see, the scheduled
run on main sees within a day and opens an issue. A required check that is
skipped must still report success, or branch protection deadlocks.

## accepts

- a change touching only paths a gated job does not read does not run that job: `tools/copy-baseline.txt`, a `tools/` script no gated job calls starts none of them
- a change a gated job can read still runs it: probe/ starts `probe` alone; panel/, lumilang/ or plugin/ start `panel`, `os-e2e` and `lvglcmp`; docs/ starts `os-e2e` alone; a pull request builds the esp32s3 probe and panel image, plus a chip a changed file names (`one_target`); other runs build every image
- a path no job's row lists - a new top-level directory or file - runs every gated job, and so does a diff that cannot be computed, including a file moved out of a build tree, and a change to the classifier itself
- a later push to a pull request skips a job only when it passed with real work on an earlier commit of the branch and neither side has changed a path it reads since; any doubt (an unprovable base, a merge of main, a rebase, an unreadable run, an API failure) runs it
- a later push whose commits since the last green head on the same base are docs, register or tests alone runs only what they reach, the panel job aside; a panel job skipped by the rule above names its run (`size_from`), whose figures the size report carries for the head
- replayed over a week of this repository's runs, the classifier skips no job that failed for a real reason, and `python3 tools/ci_replay.py replay` measures the CPU-min it saves
- a job that reads a path its row does not list fails `python3 tools/ci_changes.py check`, which reads each job's steps and the code they call, so a new step reading a new tree cannot be skipped by accident
- a diff the changes job cannot compute cleanly - a missing merge base, a script error - runs every gated job rather than skipping any of them
- every run's `what changed` job prints the change's class and the reason first, on a pull request, a push to main, a scheduled run and a manual one
- a push is classified by its commits and every one since the flashing page last published; an unreadable base, a scheduled run and a dispatch run everything; a dispatch from a base on main narrows unless a pull request built its head
- a change under one `lumilang/examples/<dir>/` runs that document's checks and the site build, no gated job and no other group; lumilang language, library or schema code runs host tests only; lumilang/engine, include or ports builds every image it reaches (#5302)
- a requirement or `requirements.yml` without a `costs:` change runs the register checks (reqtrace, id allocation, tree, vendoring); a prose-only change runs nothing; firmware, tooling and a pointer run what the class table names (`python3 tools/ci_classes.py selftest`)
- a submodule pointer moved by a change runs `tools/subpin.py check` (checked out at the pin, an ancestor of the default branch of the repository that owns it) and the consumer smoke of that pointer, nothing else
- the lumilang-tools pointer's smoke is every check that imports or reads its packages: the example documents, theme parity, the pack-and-run check, the language server, XML and formatter tests, the schema-renderer agreement, the docs site build, the register trace, `tools/lumilanggen.py --check`; the lumilang-ha pointer's is the register trace
- `logic` and `validate` still report success when no group of theirs applies, and every step of both names its group in its `if:` (`python3 tools/ci_changes.py check` fails on a step that names none), so a step added later cannot be skipped by accident
- the shared roots (build.yml, the classifier and its reader, lockfiles, the toolchain pin files, `.gitmodules`), a path no rule names, an unreadable diff and a failed `changes` job run the full pull-request set
- a pull request's build.yml edit runs the gated jobs whose definition it changed, the check groups of the `logic` and `validate` steps it added, removed or changed (every group of that job when its header, a setup step, the order or a `parallel:` block did), and the checks that read the workflow
- a build.yml edit outside `jobs:` or to `changes`, a workflow that does not parse, and the push to main that merges any build.yml edit run every job (2026-10-15; `ci_changes.py selftest`)
- the pages job publishes after every push to main but a prose-only one, and every scheduled run; an artifact the push did not build comes from the run that last published, and the virtual panel comes with the panel image it names (`tools/pages_inputs.py selftest`)
- pages fetches only what it skipped, resumably, and publishes only if all arrived whole; after a failed fetch the next push builds everything; a dispatched run queues in its own concurrency group, so a push to main does not replace it
- a performance gate (`ci_when.py --performance`: the memory and cost ratchets, the perf-fuzz bounds) runs on a pull request only when its diff touches what it measures or the label `run-perf-gates` was set at the push; a push to main, a scheduled run, a dispatch and an erroring decision run it
- the scheduled run samples the examples as a pull request does, because CI-23 bars a step that reads a growing set; checking every example stays a lab run (`check_examples.py --all`), a gap the daily run does not close
- a pull request uploads the probe, panel or APK image only when the diff touches that image's own sources (probe/; panel/, lumilang/, lumilang-tools, plugin/; android/ or the firmware's) - an unrecognised path still runs every build but uploads none of them - and the panel's PR artifact is its merged and OTA images, not flash-parts or the map
- a pull request uploads no artifact only the main-only pages job reads (lumilangdocs, lib-ha, virtual-panel), its screens only from a failing job and websim only from a green one
- an artifact only its own run reads expires after one day, one a person or a later run reads after three (pages-inputs, main's screens, `sizes-*`), `size-figures` after 30; an unread upload never fails its job; `ci_stop.py check` fails an upload without `retention-days` or `overwrite`
- python3 tools/ci_changes.py selftest proves the bucketing, including the fails-closed default and Layer B's refusals, before a pass from it is trusted
- on a pull request a job its diff cannot reach starts no runner, and `costs` starts only when its paths change; the one required check, `CI`, passes when every job passed or was skipped so (2026-12-27; once #384's in-job gate)
- builds and QEMU jobs start after `logic` and `validate` pass; the first red job cancels the run (job `stop`, alone with `actions: write`; a fork's token cannot, so it runs on); scheduled and manual runs run all (2026-12-27)
- a pull request runs the docs editor (WEB-12) only when it touches docs/, tools/websim/, tools/ci_par.py, the lumilang-mcp pointer, the root npm manifests, lumilang/examples/watch-launcher/ or build.yml, and says so when it does not; every push to main and the scheduled run run it
- on a pull request the first red step of a job a required check reads stops every other heavy job within about 30 s plus the running step's kill; each reports `failure` with the reason and parks its build trees, the red job runs on, and lv-obj-records-poc is never stopped (`python3 tools/ci_stop.py selftest`)
- a step in the post-merge tier names `github.event_name != 'pull_request'` in its `if:`, so it runs on every push to main and the scheduled run and never on a pull request; it joined by the three criteria above, with the run counts in its pull request
- a push to main or a scheduled run with a failed job opens the issue `Main is red after a merge` (label ci-post-merge), assigned to the repository owner, or comments on the open one, with the failed jobs and the first-parent merges since the last green run of that event (`tools/dailyreport.py`); nothing is reverted; `Daily CI is red` is retired
- pages runs on a push to main under `!cancelled()` (a plain `if:` inherits a transitive skip, issue #379), and its first step refuses to publish unless probe, validate, logic, panel and os-e2e each report success; it keeps its inputs (`pages-inputs`) before it pushes
- a push to main whose commit the merge queue already built whole (a `merge_group` run of `build` on exactly that sha, newest one, ended `success`) repeats nothing: its diff from itself is class `none`, `CI` reports, and the run's notice and summary name the queue run (`python3 tools/ci_queue_tested.py selftest`: a green queue run spares it; none, a red, cancelled or still running one, another sha, another event, a short sha and an unreadable answer run everything; and the bucket step has no `merge_group` arm, so the queue run is the full run); a direct push, an admin merge or a queue run that was not green runs everything as before; the post-merge tier's steps run in the queue run, not again in that push
- the 2x renderer's three commands (the host density check, the browser density check and the resident instance at density 2) run side by side in the browser-simulator job, which they led for 8 min one after the other: they read the built module and the examples and write nowhere another one reads (`tools/ci_par.py -j 3` in the step)

## note

Decided 2026-10-04: classes by change type, one scheduled run a day checks
everything. 2026-10-05: os-e2e stopped waiting for logic and validate. 2026-10-14: probe and panel stopped
waiting too (CI-37; all builds wait again since 2026-12-27), and the post-merge tier was added; a step moves there
only when it caught no real failure over the window, another step guards the
same behaviour, and nothing ships before it. A post-merge red is never
reverted automatically. 2026-09-29: the Actions storage quota was hit (11.7
GiB), hence one-day artifacts for pull requests; again 2026-12-24. Reopen if a narrow run misses
a failure the daily run then finds twice. 2026-12-29: the push after a queue merge runs nothing again (the queue's run is the same commit and the same full run; cost of the repeat measured 25 to 32 min and 31 jobs per merge, and queue runs that overlapped it took 25 to 31 min against 23 and 24 without); what only that push made, the probe's resolved-components cache entry on main, is made by the nightly run on main (a PR or queue run that misses it resolves it once from the registry, about 96 MB).
